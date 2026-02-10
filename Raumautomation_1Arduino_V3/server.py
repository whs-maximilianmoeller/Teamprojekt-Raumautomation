
import threading
import time
import json
import sqlite3
import serial
import serial.tools.list_ports
from flask import Flask, jsonify, request, send_from_directory
from datetime import datetime

# --- KONFIGURATION ---
DB_NAME = "measurements.db" # Name der SQLite Datenbank-Datei
SERIAL_BAUDRATE = 9600      # Baudrate für die serielle Kommunikation (muss mit Arduino übereinstimmen)
PORT = 8000                 # Port, auf dem der Webserver läuft

app = Flask(__name__) # Erstellt die Flask Web-Applikation

# --- STATUS (GLOBALER ZUSTAND) ---
# Globaler Speicher für die aktuellsten Daten vom Arduino.
# Dient als "Cache", damit die API-Anfragen nicht warten müssen.
latest_data = {
    "temp": 0.0,
    "hum": 0.0,
    "pwm": 0,
    "mode": "Unknown",
    "sub": "",
    "target": 0,
    "heater": 0,
    "status": "Unknown",
    "timestamp": None,
    "connected": False
}

serial_connection = None       # Das Serielle Verbindungsobjekt
stop_event = threading.Event() # Event zum Stoppen des Hintergrund-Threads

# --- DATENBANK ---
def init_db():
    """Erstellt die Datenbank-Tabelle, falls sie noch nicht existiert."""
    conn = sqlite3.connect(DB_NAME)
    c = conn.cursor()
    # Tabelle 'data' anlegen mit Spalten für Zeit, Temp, Feuchte, PWM, Modus und Heizung
    c.execute('''CREATE TABLE IF NOT EXISTS data
                 (id INTEGER PRIMARY KEY AUTOINCREMENT,
                  timestamp DATETIME DEFAULT CURRENT_TIMESTAMP,
                  temperature REAL,
                  humidity REAL,
                  pwm INTEGER,
                  mode TEXT,
                  heater INTEGER DEFAULT 0)''')
    
    # Check ob die Spalte 'heater' existiert (für Datenbank-Migration bei alten Versionen)
    try:
        c.execute("SELECT heater FROM data LIMIT 1")
    except sqlite3.OperationalError:
        print("Migrating DB: Adding heater column...")
        c.execute("ALTER TABLE data ADD COLUMN heater INTEGER DEFAULT 0")

    conn.commit()
    conn.close()

def log_data(temp, hum, pwm, mode, heater):
    """Speichert eine neue Messung in der Datenbank."""
    try:
        conn = sqlite3.connect(DB_NAME)
        c = conn.cursor()
        c.execute("INSERT INTO data (temperature, humidity, pwm, mode, heater) VALUES (?, ?, ?, ?, ?)",
                  (temp, hum, pwm, mode, heater))
        conn.commit()
        conn.close()
    except Exception as e:
        print(f"DB Error: {e}")

# --- SERIELLER HINTERGRUND-WORKER ---
def serial_worker():
    """
    Dieser Thread läuft im Hintergrund und kümmert sich um die Serielle Verbindung.
    Er liest Daten vom Arduino, aktualisiert den globalen Status und schreibt in die DB.
    """
    global serial_connection, latest_data
    print("Background worker: Starting...")

    while not stop_event.is_set():
        # Falls keine Verbindung besteht, versuchen wir eine aufzubauen
        if serial_connection is None or not serial_connection.is_open:
            # Suche nach USB-Geräten (MAC OS Stil)
            ports = [p.device for p in serial.tools.list_ports.comports() if 'usbmodem' in p.device or 'usbserial' in p.device or 'COM' in p.device]
            if ports:
                try:
                    print(f"Connecting to {ports[0]}...")
                    serial_connection = serial.Serial(ports[0], SERIAL_BAUDRATE, timeout=1)
                    time.sleep(2) # Warten auf Arduino-Reset
                    latest_data["connected"] = True
                    print("Connected!")
                except Exception as e:
                    print(f"Connection failed: {e}")
                    time.sleep(2)
            else:
                # print("No ports found, waiting...")
                latest_data["connected"] = False
                time.sleep(2)
            continue
        
        try:
            # Wenn Daten im Puffer sind, lesen wir diese
            if serial_connection.in_waiting:
                line = serial_connection.readline().decode('utf-8').strip()
                if not line:
                    continue
                
                try:
                    # JSON parsen
                    data = json.loads(line)
                    # Globalen Status aktualisieren
                    latest_data.update(data)
                    latest_data["timestamp"] = datetime.now().isoformat()
                    latest_data["connected"] = True
                    
                    # In die Datenbank loggen (nur wenn gültige Messwerte dabei sind)
                    if "temp" in data and "hum" in data:
                        log_data(data.get("temp", 0), 
                                 data.get("hum", 0), 
                                 data.get("pwm", 0), 
                                 data.get("mode", "Unknown"),
                                 data.get("heater", 0))
                        
                except json.JSONDecodeError:
                    print(f"Invalid JSON: {line}")
        except Exception as e:
            print(f"Serial Error: {e}")
            # Bei Fehler Verbindung schließen und neu verbinden lassen
            if serial_connection:
                serial_connection.close()
            serial_connection = None
            latest_data["connected"] = False
            
    if serial_connection:
        serial_connection.close()

# --- WEB ROUTES (API) ---

@app.route('/')
def serve_index():
    """Liefert die Webseite (Dashboard) aus."""
    return send_from_directory('.', 'index.html')

@app.route('/api/live', methods=['GET'])
def get_live():
    """API-Endpunkt für das Frontend, um die aktuellen Live-Daten zu holen."""
    return jsonify(latest_data)

@app.route('/api/history', methods=['GET'])
def get_history():
    """API-Endpunkt für historische Daten (für den Graphen)."""
    # Hole die letzten 300 Einträge
    conn = sqlite3.connect(DB_NAME)
    conn.row_factory = sqlite3.Row
    c = conn.cursor()
    c.execute("SELECT * FROM data ORDER BY id DESC LIMIT 300")
    rows = c.fetchall()
    conn.close()
    
    # Umdrehen, damit die ältesten Daten zuerst kommen (für den Graphen)
    data = [dict(row) for row in reversed(rows)]
    return jsonify(data)

@app.route('/api/control', methods=['POST'])
def send_control():
    """API-Endpunkt, um Befehle vom Frontend an den Arduino zu senden."""
    global serial_connection
    if serial_connection and serial_connection.is_open:
        cmd = request.json # JSON-Payload vom Frontend
        cmd_str = json.dumps(cmd) + "\n" # Als JSON-String mit Zeilenumbruch an Arduino senden
        try:
            serial_connection.write(cmd_str.encode('utf-8'))
            return jsonify({"status": "sent", "cmd": cmd})
        except Exception as e:
            return jsonify({"error": str(e)}), 500
    else:
        return jsonify({"error": "Not connected to Arduino"}), 503

if __name__ == '__main__':
    init_db() # Datenbank initialisieren
    
    # Startet den seriellen Worker-Thread im Hintergrund
    t = threading.Thread(target=serial_worker, daemon=True)
    t.start()
    
    print(f"Server starting at http://localhost:{PORT}")
    try:
        # Startet den Flask Webserver
        app.run(port=PORT, debug=True, use_reloader=False) 
    except KeyboardInterrupt:
        stop_event.set()
