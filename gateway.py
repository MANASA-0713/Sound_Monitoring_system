"""Laptop gateway for the Smart Sound Monitoring system.

- Sets the ESP32's RTC from the laptop clock every time it starts
- Reads DATA / ALERT lines from the ESP32 over USB serial
- Logs every reading to a CSV file
- Sends a Telegram message when the ESP32 reports a sustained violation

Install:  pip install pyserial requests
Run:      python gateway.py

Telegram: paste your bot token and chat ID in the Settings section below.
Keep this file private (do not share it or upload it anywhere).
"""
import csv
import datetime
import os
import time

import requests
import serial

# ---------- Settings ----------
PORT = "COM9"            # your ESP32 port (check Tools > Port in Arduino IDE)
BAUD = 115200
BOT_TOKEN = "9072964559:AAGr_bv4JeCct1fzxyJNK4N_oZ-7alDOas8"   # from @BotFather (use the NEW token after /revoke)
CHAT_ID = "8866529061"           # your chat ID (a number)
COOLDOWN_SEC = 120       # minimum gap between two alerts
LOG_FILE = "noise_log.csv"

# Used when the GPS has no fix (for example indoors)
VENUE_NAME = "SRM UNIVERSITY"
VENUE_ADDRESS = "Amaravati, Andhra Pradesh"


def telegram_ready():
    return bool(BOT_TOKEN) and bool(CHAT_ID) and "PASTE" not in BOT_TOKEN and "PASTE" not in CHAT_ID


def send_telegram(text):
    if not telegram_ready():
        print("Telegram not configured: paste BOT_TOKEN and CHAT_ID in gateway.py")
        return
    url = f"https://api.telegram.org/bot{BOT_TOKEN}/sendMessage"
    try:
        r = requests.post(url, data={"chat_id": CHAT_ID, "text": text}, timeout=10)
        print("Telegram:", r.status_code)
        if r.status_code != 200:
            print("Telegram reply:", r.text)
    except requests.RequestException as e:
        print("Telegram failed:", type(e).__name__)


def log_row(kind, ts, db, limit, lat, lon, sats):
    new_file = not os.path.exists(LOG_FILE)
    with open(LOG_FILE, "a", newline="") as f:
        w = csv.writer(f)
        if new_file:
            w.writerow(["type", "timestamp", "db", "limit", "lat", "lon", "sats"])
        w.writerow([kind, ts, db, limit, lat, lon, sats])


def sync_time(ser):
    stamp = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
    ser.write(f"SETTIME,{stamp}\n".encode())
    print(f"Sent laptop time to ESP32: {stamp}")


def open_port():
    while True:
        try:
            ser = serial.Serial(PORT, BAUD, timeout=2)
            print(f"Connected to {PORT}")
            time.sleep(3)              # the ESP32 restarts when the port opens
            ser.reset_input_buffer()
            sync_time(ser)
            return ser
        except serial.SerialException as e:
            print(f"Cannot open {PORT}: {e}")
            print("Close the Arduino Serial Monitor and check the cable. Retrying in 3 s...")
            time.sleep(3)


def handle_line(line, state):
    parts = line.split(",")
    if parts[0] not in ("DATA", "ALERT") or len(parts) not in (6, 7):
        print(line)                    # INFO lines and anything else
        return

    if len(parts) == 7:
        kind, ts, db, limit, lat, lon, sats = parts
    else:                              # older sketch without satellite count
        kind, ts, db, limit, lat, lon = parts
        sats = "NA"

    try:
        float(db); float(limit)
        has_fix = float(lat) != 0.0 or float(lon) != 0.0
    except ValueError:
        print("Skipped malformed line:", line)
        return

    where = f"{lat},{lon}" if has_fix else "no fix (preset venue)"
    print(f"{kind} {ts} {db} dB (limit {limit}) | sats: {sats} | location: {where}")
    log_row(kind, ts, db, limit, lat, lon, sats)

    if kind == "ALERT" and time.time() - state["last_alert"] > COOLDOWN_SEC:
        if has_fix:
            place = f"{lat}, {lon}\nMap: https://maps.google.com/?q={lat},{lon}"
        else:
            place = f"{VENUE_NAME}, {VENUE_ADDRESS} (preset, no GPS fix)"
        msg = (
            "NOISE LIMIT VIOLATION\n"
            f"Time: {ts}\n"
            f"Measured: {db} dB\n"
            f"Permitted limit: {limit} dB\n"
            f"Satellites: {sats}\n"
            f"Location: {place}"
        )
        send_telegram(msg)
        state["last_alert"] = time.time()


def main():
    state = {"last_alert": 0}
    if not telegram_ready():
        print("Warning: BOT_TOKEN / CHAT_ID not filled in, so alerts will be logged but not sent.")
    ser = open_port()
    print("Listening... (Ctrl+C to stop)")
    try:
        while True:
            try:
                line = ser.readline().decode(errors="ignore").strip()
            except serial.SerialException:
                print("Serial connection lost, reconnecting...")
                try:
                    ser.close()
                except Exception:
                    pass
                ser = open_port()
                continue
            if line:
                handle_line(line, state)
    except KeyboardInterrupt:
        print("\nStopped.")
        ser.close()


if __name__ == "__main__":
    main()