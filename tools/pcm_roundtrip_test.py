import argparse
import math
import struct
import threading
import time
import wave
from dataclasses import dataclass
from pathlib import Path

try:
    import serial
except ImportError as exc:  # pragma: no cover - import guard
    raise SystemExit("pyserial is required. Install it with: pip install pyserial") from exc


MAGIC = 0x314D4350  # "PCM1"
HEADER_FORMAT = "<IHIH"
HEADER_SIZE = struct.calcsize(HEADER_FORMAT)
MAX_PAYLOAD_SIZE = 256
DEFAULT_BAUD = 921600


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF

    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            if crc & 0x8000:
                crc = ((crc << 1) ^ 0x1021) & 0xFFFF
            else:
                crc = (crc << 1) & 0xFFFF

    return crc


def build_frame(sequence: int, payload: bytes) -> bytes:
    header = struct.pack(
        HEADER_FORMAT,
        MAGIC,
        len(payload),
        sequence,
        crc16_ccitt(payload),
    )
    return header + payload


@dataclass
class AudioSpec:
    sample_rate: int
    channels: int
    sample_width_bytes: int
    payload: bytes
    source_name: str


class FrameParser:
    def __init__(self, max_payload_size: int) -> None:
        self.max_payload_size = max_payload_size
        self.buffer = bytearray()
        self.magic_bytes = struct.pack("<I", MAGIC)
        self.bad_crc = 0
        self.bad_headers = 0
        self.skipped_bytes = 0

    def feed(self, data: bytes) -> list[tuple[int, bytes]]:
        self.buffer.extend(data)
        frames: list[tuple[int, bytes]] = []

        while True:
            index = self.buffer.find(self.magic_bytes)
            if index < 0:
                keep = len(self.magic_bytes) - 1
                if len(self.buffer) > keep:
                    self.skipped_bytes += len(self.buffer) - keep
                    del self.buffer[:-keep]
                break

            if index > 0:
                self.skipped_bytes += index
                del self.buffer[:index]

            if len(self.buffer) < HEADER_SIZE:
                break

            magic, payload_length, sequence, checksum = struct.unpack_from(
                HEADER_FORMAT, self.buffer
            )

            if magic != MAGIC or payload_length > self.max_payload_size:
                self.bad_headers += 1
                del self.buffer[0]
                continue

            frame_size = HEADER_SIZE + payload_length
            if len(self.buffer) < frame_size:
                break

            payload = bytes(self.buffer[HEADER_SIZE:frame_size])
            del self.buffer[:frame_size]

            if crc16_ccitt(payload) != checksum:
                self.bad_crc += 1
                continue

            frames.append((sequence, payload))

        return frames


class RxReader(threading.Thread):
    def __init__(self, serial_port: serial.Serial, max_payload_size: int) -> None:
        super().__init__(daemon=True)
        self.serial_port = serial_port
        self.parser = FrameParser(max_payload_size)
        self.stop_event = threading.Event()
        self.lock = threading.Lock()
        self.received: dict[int, bytes] = {}
        self.error_message: str | None = None

    def run(self) -> None:
        try:
            while not self.stop_event.is_set():
                chunk = self.serial_port.read(4096)
                if not chunk:
                    continue

                frames = self.parser.feed(chunk)
                if not frames:
                    continue

                with self.lock:
                    for sequence, payload in frames:
                        self.received.setdefault(sequence, payload)
        except (serial.SerialException, OSError) as exc:
            self.error_message = str(exc)

    def snapshot(self) -> dict[int, bytes]:
        with self.lock:
            return dict(self.received)

    def stop(self) -> None:
        self.stop_event.set()


def generate_tone(
    sample_rate: int,
    seconds: float,
    bits: int,
    channels: int,
    frequency_hz: float,
) -> AudioSpec:
    sample_count = int(sample_rate * seconds)
    payload = bytearray()

    for index in range(sample_count):
        angle = 2.0 * math.pi * frequency_hz * index / sample_rate
        value = math.sin(angle)

        if bits == 8:
            sample = bytes([max(0, min(255, int(127.5 + 127.5 * value)))])
        elif bits == 16:
            sample = struct.pack("<h", int(32767 * value))
        else:
            raise ValueError("Only 8-bit and 16-bit PCM are supported.")

        payload.extend(sample * channels)

    return AudioSpec(
        sample_rate=sample_rate,
        channels=channels,
        sample_width_bytes=bits // 8,
        payload=bytes(payload),
        source_name=f"{frequency_hz:g} Hz tone",
    )


def load_wav(path: Path) -> AudioSpec:
    with wave.open(str(path), "rb") as wav_file:
        channels = wav_file.getnchannels()
        sample_width_bytes = wav_file.getsampwidth()
        sample_rate = wav_file.getframerate()
        frame_count = wav_file.getnframes()
        payload = wav_file.readframes(frame_count)

    if sample_width_bytes not in (1, 2):
        raise ValueError("Only 8-bit and 16-bit WAV files are supported.")

    return AudioSpec(
        sample_rate=sample_rate,
        channels=channels,
        sample_width_bytes=sample_width_bytes,
        payload=payload,
        source_name=str(path),
    )


def split_payload(payload: bytes, chunk_size: int) -> list[bytes]:
    return [payload[index:index + chunk_size] for index in range(0, len(payload), chunk_size)]


def wire_byte_rate(payload_byte_rate: float, payload_size: int) -> float:
    overhead = HEADER_SIZE / payload_size
    return payload_byte_rate * (1.0 + overhead)


def save_wave(path: Path, audio: AudioSpec, payload: bytes) -> None:
    with wave.open(str(path), "wb") as wav_file:
        wav_file.setnchannels(audio.channels)
        wav_file.setsampwidth(audio.sample_width_bytes)
        wav_file.setframerate(audio.sample_rate)
        wav_file.writeframes(payload)


def open_serial_port(
    port_name: str,
    baud: int,
    retries: int,
    retry_delay: float,
    write_timeout: float,
) -> serial.Serial:
    last_error: Exception | None = None

    for attempt in range(retries):
        try:
            return serial.Serial(port_name, baud, timeout=0.05, write_timeout=write_timeout)
        except serial.SerialException as exc:
            last_error = exc
            if attempt + 1 >= retries:
                break
            time.sleep(retry_delay)

    raise SystemExit(
        "Could not open the COM port after multiple attempts. "
        "Make sure Arduino IDE Serial Monitor is closed and the port number is correct.\n"
        f"Details: {last_error}"
    )


def reset_serial_device(
    serial_port: serial.Serial,
    pulse_seconds: float,
) -> None:
    try:
        serial_port.dtr = False
        serial_port.rts = False
        time.sleep(pulse_seconds)
        serial_port.reset_input_buffer()
        serial_port.reset_output_buffer()
        serial_port.dtr = True
        serial_port.rts = True
    except (serial.SerialException, OSError, AttributeError):
        pass

def reset_and_reopen_serial_port(
    serial_port: serial.Serial,
    port_name: str,
    baud: int,
    pulse_seconds: float,
    settle_seconds: float,
    retries: int,
    retry_delay: float,
    write_timeout: float,
) -> serial.Serial:
    reset_serial_device(serial_port, pulse_seconds)
    try:
        serial_port.close()
    except (serial.SerialException, OSError):
        pass

    time.sleep(settle_seconds)
    reopened = open_serial_port(
        port_name,
        baud,
        retries=retries,
        retry_delay=retry_delay,
        write_timeout=write_timeout,
    )
    try:
        reopened.reset_input_buffer()
        reopened.reset_output_buffer()
    except (serial.SerialException, OSError):
        pass
    return reopened


def write_frame_with_retries(
    serial_port: serial.Serial,
    frame: bytes,
    chunk_size: int,
    retries: int,
    retry_delay: float,
) -> None:
    view = memoryview(frame)
    offset = 0
    attempts = 0

    while offset < len(frame):
        try:
            end = min(offset + chunk_size, len(frame))
            written = serial_port.write(view[offset:end])
            if written <= 0:
                raise serial.SerialTimeoutException("write returned 0 bytes")
            offset += written
            attempts = 0
        except (serial.SerialTimeoutException, serial.SerialException, OSError) as exc:
            attempts += 1
            if attempts > retries:
                raise SystemExit(
                    "TX serial write stalled during the test. "
                    "This usually means the board reset, USB CDC is overloaded, or the COM port changed.\n"
                    f"Details: {exc}"
                ) from exc
            time.sleep(retry_delay)


def build_argument_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="Stream PCM over TX ESP32 and verify the returned bytes from RX ESP32."
    )
    parser.add_argument("--tx-port", default="COM5", help="USB serial port for the TX ESP32.")
    parser.add_argument("--rx-port", default="COM6", help="USB serial port for the RX ESP32.")
    parser.add_argument("--baud", type=int, default=DEFAULT_BAUD, help="USB serial baud rate.")
    parser.add_argument(
        "--payload-size",
        type=int,
        default=192,
        help="PCM payload bytes per packet. Must be <= 256.",
    )
    parser.add_argument("--seconds", type=float, default=5.0, help="Length of generated tone.")
    parser.add_argument("--sample-rate", type=int, default=8000, help="Sample rate for generated tone.")
    parser.add_argument(
        "--bits",
        type=int,
        choices=(8, 16),
        default=8,
        help="Generated PCM sample width in bits.",
    )
    parser.add_argument("--channels", type=int, default=1, help="Number of generated tone channels.")
    parser.add_argument(
        "--tone-frequency",
        type=float,
        default=440.0,
        help="Frequency of the generated tone in Hz.",
    )
    parser.add_argument("--wav", type=Path, help="Optional WAV file to send instead of a generated tone.")
    parser.add_argument(
        "--startup-wait",
        type=float,
        default=4.0,
        help="Seconds to wait after opening the serial ports before streaming.",
    )
    parser.add_argument(
        "--save-rx-wav",
        type=Path,
        help="Optional path to save the received payload as a WAV file.",
    )
    parser.add_argument(
        "--bytes-per-second",
        type=float,
        help="Optional payload pacing rate in bytes/second. Overrides the natural audio byte rate.",
    )
    parser.add_argument(
        "--reset-ports",
        action=argparse.BooleanOptionalAction,
        default=False,
        help="Pulse/reset the COM ports before each run. Disabled by default because ESP32-S3 USB CDC can become unstable when reset from the host.",
    )
    parser.add_argument(
        "--port-open-retries",
        type=int,
        default=5,
        help="How many times to retry opening each COM port.",
    )
    parser.add_argument(
        "--port-open-retry-delay",
        type=float,
        default=1.0,
        help="Seconds to wait between COM port open retries.",
    )
    parser.add_argument(
        "--port-reset-pulse",
        type=float,
        default=0.25,
        help="Seconds to hold the reset control lines low when resetting the ports.",
    )
    parser.add_argument(
        "--port-reset-settle",
        type=float,
        default=3.0,
        help="Seconds to wait after resetting the ports before starting the test.",
    )
    parser.add_argument(
        "--serial-write-timeout",
        type=float,
        default=10.0,
        help="Seconds to allow a TX COM-port write to block before timing out.",
    )
    parser.add_argument(
        "--serial-write-chunk",
        type=int,
        default=32,
        help="How many bytes to write to the TX COM port at a time.",
    )
    parser.add_argument(
        "--serial-write-retries",
        type=int,
        default=5,
        help="How many times to retry a stalled TX serial write chunk.",
    )
    parser.add_argument(
        "--serial-write-retry-delay",
        type=float,
        default=0.5,
        help="Seconds to wait before retrying a stalled TX serial write chunk.",
    )
    return parser


def main() -> None:
    args = build_argument_parser().parse_args()

    if args.payload_size <= 0 or args.payload_size > MAX_PAYLOAD_SIZE:
        raise SystemExit(f"--payload-size must be between 1 and {MAX_PAYLOAD_SIZE}.")
    if args.serial_write_chunk <= 0:
        raise SystemExit("--serial-write-chunk must be positive.")
    if args.serial_write_retries < 0:
        raise SystemExit("--serial-write-retries cannot be negative.")
    if args.serial_write_retry_delay < 0:
        raise SystemExit("--serial-write-retry-delay cannot be negative.")
    if args.serial_write_timeout <= 0:
        raise SystemExit("--serial-write-timeout must be positive.")

    if args.wav:
        audio = load_wav(args.wav)
    else:
        audio = generate_tone(
            sample_rate=args.sample_rate,
            seconds=args.seconds,
            bits=args.bits,
            channels=args.channels,
            frequency_hz=args.tone_frequency,
        )

    source_chunks = split_payload(audio.payload, args.payload_size)
    expected_frames = {
        sequence: chunk for sequence, chunk in enumerate(source_chunks)
    }
    frame_count = len(expected_frames)

    if frame_count == 0:
        raise SystemExit("No PCM data to send.")

    audio_byte_rate = audio.sample_rate * audio.channels * audio.sample_width_bytes
    send_byte_rate = args.bytes_per_second if args.bytes_per_second else audio_byte_rate
    if send_byte_rate <= 0:
        raise SystemExit("--bytes-per-second must be positive.")
    estimated_wire_rate = wire_byte_rate(send_byte_rate, args.payload_size)
    max_serial_byte_rate = args.baud / 10.0

    print(f"Source: {audio.source_name}")
    print(
        "Audio format: "
        f"{audio.sample_rate} Hz, {audio.channels} channel(s), {audio.sample_width_bytes * 8}-bit"
    )
    print(f"PCM bytes: {len(audio.payload)} across {frame_count} packet(s)")
    print(f"Payload pacing rate: {send_byte_rate:.1f} B/s")
    print(f"Estimated wire rate: {estimated_wire_rate:.1f} B/s at {args.baud} baud")

    if estimated_wire_rate > 0.8 * max_serial_byte_rate:
        print("Warning: serial link is close to saturation. Reduce sample rate or increase baud.")

    tx_serial = open_serial_port(
        args.tx_port,
        args.baud,
        retries=args.port_open_retries,
        retry_delay=args.port_open_retry_delay,
        write_timeout=args.serial_write_timeout,
    )
    rx_serial = open_serial_port(
        args.rx_port,
        args.baud,
        retries=args.port_open_retries,
        retry_delay=args.port_open_retry_delay,
        write_timeout=args.serial_write_timeout,
    )
    reader: RxReader | None = None

    try:
        if args.reset_ports:
            tx_serial = reset_and_reopen_serial_port(
                tx_serial,
                args.tx_port,
                args.baud,
                pulse_seconds=args.port_reset_pulse,
                settle_seconds=args.port_reset_settle,
                retries=args.port_open_retries,
                retry_delay=args.port_open_retry_delay,
                write_timeout=args.serial_write_timeout,
            )
            rx_serial = reset_and_reopen_serial_port(
                rx_serial,
                args.rx_port,
                args.baud,
                pulse_seconds=args.port_reset_pulse,
                settle_seconds=args.port_reset_settle,
                retries=args.port_open_retries,
                retry_delay=args.port_open_retry_delay,
                write_timeout=args.serial_write_timeout,
            )

        time.sleep(args.startup_wait)
        tx_serial.reset_input_buffer()
        tx_serial.reset_output_buffer()
        rx_serial.reset_input_buffer()
        rx_serial.reset_output_buffer()

        reader = RxReader(rx_serial, args.payload_size)
        reader.start()

        start_time = time.perf_counter()
        pcm_sent = 0

        for sequence, payload in expected_frames.items():
            write_frame_with_retries(
                tx_serial,
                build_frame(sequence, payload),
                chunk_size=args.serial_write_chunk,
                retries=args.serial_write_retries,
                retry_delay=args.serial_write_retry_delay,
            )
            pcm_sent += len(payload)

            target_time = start_time + pcm_sent / send_byte_rate
            delay = target_time - time.perf_counter()
            if delay > 0:
                time.sleep(delay)

        tx_serial.flush()

        deadline = time.monotonic() + max(2.0, len(audio.payload) / send_byte_rate + 1.5)
        while time.monotonic() < deadline:
            if reader.error_message:
                raise SystemExit(
                    "RX serial connection dropped during the test. "
                    "This usually means the board reset, the COM port changed, or another app touched it.\n"
                    f"Details: {reader.error_message}"
                )
            if len(reader.snapshot()) >= frame_count:
                break
            time.sleep(0.05)

    finally:
        if reader is not None:
            reader.stop()
            reader.join(timeout=1.0)
        tx_serial.close()
        rx_serial.close()

    if reader is None:
        raise SystemExit("RX reader did not start.")

    received_frames = reader.snapshot()

    missing_packets = 0
    mismatched_packets = 0
    mismatched_bytes = 0
    received_payload_ordered = bytearray()

    for sequence in range(frame_count):
        expected_payload = expected_frames[sequence]
        actual_payload = received_frames.get(sequence)

        if actual_payload is None:
            missing_packets += 1
            continue

        received_payload_ordered.extend(actual_payload)

        if actual_payload == expected_payload:
            continue

        mismatched_packets += 1
        compare_length = min(len(expected_payload), len(actual_payload))
        mismatched_bytes += sum(
            1
            for index in range(compare_length)
            if expected_payload[index] != actual_payload[index]
        )
        mismatched_bytes += abs(len(expected_payload) - len(actual_payload))

    extra_packets = max(0, len(received_frames) - frame_count)
    packet_loss_rate = missing_packets / frame_count
    byte_error_rate = mismatched_bytes / len(audio.payload)

    print()
    print("Verification summary")
    print(f"Packets sent: {frame_count}")
    print(f"Packets received: {len(received_frames)}")
    print(f"Missing packets: {missing_packets}")
    print(f"Extra packets: {extra_packets}")
    print(f"Mismatched packets: {mismatched_packets}")
    print(f"Mismatched bytes: {mismatched_bytes}")
    print(f"Packet loss rate: {packet_loss_rate:.6f}")
    print(f"Byte error rate: {byte_error_rate:.6f}")
    print(f"Parser skipped bytes on RX serial: {reader.parser.skipped_bytes}")
    print(f"Parser bad headers on RX serial: {reader.parser.bad_headers}")
    print(f"Parser bad CRC frames on RX serial: {reader.parser.bad_crc}")

    if args.save_rx_wav:
        save_wave(args.save_rx_wav, audio, bytes(received_payload_ordered))
        print(f"Saved received audio to {args.save_rx_wav}")


if __name__ == "__main__":
    main()
