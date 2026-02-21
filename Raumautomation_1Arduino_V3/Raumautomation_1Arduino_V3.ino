/**
 * Raumautomation_1Arduino_V3
 *
 * Haupt-Steuerungscode für das "WHS Raumlüftungsprojekt".
 * Dieser Sketch liest Temperatur- und Feuchtigkeitsdaten von einem AM2315
 * Sensor und steuert basierend darauf einen 12V Lüfter sowie eine Heizung. Die
 * Kommunikation mit dem Server (Python/Raspberry Pi) erfolgt über die serielle
 * Schnittstelle (USB) mittels JSON.
 *
 * Hardware-Übersicht:
 * - Arduino Uno (Mikrocontroller)
 * - AM2315 Sensor: Verbunden über I2C (SDA, SCL) für Temperatur und Feuchte.
 * - 12V PWM Lüfter: Angeschlossen an Pin 9 (PWM-fähig).
 * - Heizungs-Relais: Angeschlossen an Pin 8 (Digital Output).
 *
 * Verwendete Bibliotheken:
 * - Adafruit AM2315: Zum Auslesen des Sensors.
 * - ArduinoJson (Version 6+): Zum Senden und Empfangen von Daten im
 * JSON-Format.
 */

#include <Adafruit_AM2315.h> // Bibliothek für den Sensor
#include <ArduinoJson.h>     // Bibliothek für JSON-Kommunikation
#include <Wire.h>            // Bibliothek für I2C-Kommunikation

// --- Konfiguration ---
// Pin-Definitionen für die angeschlossene Hardware
const int FAN_PIN = 9;    // Der Lüfter wird über Pin 9 per PWM gesteuert
const int HEATER_PIN = 8; // Das Heizungs-Relais hängt an Pin 8 (An/Aus)
const long INTERVAL =
    2000; // Zeitintervall für die Regelung: 2000 Millisekunden = 2 Sekunden

// Schwellenwerte für die Zweipunktregelung (konfigurierbar über Serial)
float tempLow = 20.0;  // Unterer Schwellenwert: darunter wird geheizt
float tempHigh = 22.0; // Oberer Schwellenwert: darüber wird gekühlt

// --- Globale Variablen ---
Adafruit_AM2315 am2315; // Instanz des Sensor-Objekts
unsigned long previousMillis =
    0; // Speichert den Zeitpunkt der letzten Messung für das Intervall

// Status Variablen (Speichern den aktuellen Zustand des Systems)
String currentMode = "Auto"; // Der aktuelle Betriebsmodus: "Auto" oder "Manual"
String manualSubMode =
    "PWM"; // Untermodus für manuelle Steuerung: "PWM" (Manuelle Leistung),
           // "TEMP" (Ziel-Temperatur), "HUM" (Ziel-Feuchte)

// Messwerte und Ausgabewerte
int currentPwm = 0; // Aktueller PWM-Wert für den Lüfter (0-255, wobei 255 =
                    // 100% Leistung ist)
float temp = 0.0;   // Aktuelle gemessene Temperatur in °C
float hum = 0.0;    // Aktuelle gemessene Luftfeuchtigkeit in %

// Status für Heizung und Text-Status für die Anzeige
int heaterStatus = 0; // Zustand der Heizung: 0 = Aus, 1 = An
String statusText =
    "Ideal"; // Textueller Status für das Dashboard: "Heizen", "Ideal", "Kühlen"

// Hysterese: Speichert den letzten Regelzustand für das Totband
String lastAutoAction =
    "Ideal"; // Vorheriger Auto-Zustand: "Heizen", "Kühlen" oder "Ideal"

// Sensor-Überwachung: Erkennt ausgefallene Sensoren
bool sensorOk = true;             // true = Sensor liefert gültige Daten
int sensorFehlerZaehler = 0;      // Zählt aufeinanderfolgende Lesefehler
const int MAX_SENSOR_FEHLER = 5;  // Nach 5 Fehlern: Sicherheitsabschaltung

// Zielwerte für die Regelung (können über das Dashboard geändert werden)
float targetTemp = 25.0; // Standard Ziel-Temperatur
float targetHum = 60.0;  // Standard Ziel-Feuchtigkeit
int manualTargetPwm = 0; // Manuell gesetzter PWM Wert (wenn Modus = PWM)

// JSON Buffer für die serielle Kommunikation
// docOut: Zum Erstellen der JSON-Nachricht, die an den PC gesendet wird.
// docIn:  Zum Speichern der empfangenen JSON-Befehle vom PC.
StaticJsonDocument<512> docOut;
StaticJsonDocument<512> docIn;

/**
 * setup()
 * Wird einmalig beim Start des Arduinos ausgeführt.
 * Hier werden Pins konfiguriert und der Sensor initialisiert.
 */
void setup() {
  Serial.begin(9600); // Startet die serielle Kommunikation mit 9600 aud für
                      // Debugging/JSON

  // Konfiguration der Pins als Ausgänge
  pinMode(FAN_PIN, OUTPUT);
  pinMode(HEATER_PIN, OUTPUT);

  // Initiale Zustände setzen (Alles aus)
  analogWrite(FAN_PIN, 0);       // Lüfter aus (0 PWM)
  digitalWrite(HEATER_PIN, LOW); // Heizung aus (Relais offen)

  delay(1000); // Kurze Wartezeit, damit sich Sensoren stabilisieren können

  // Versuch, den Sensor zu starten
  sensorOk = am2315.begin();
  if (!sensorOk) {
    // Falls der Sensor nicht gefunden wird, sende eine Fehlermeldung per JSON
    Serial.println("{\"error\": \"Sensor AM2315 nicht gefunden!\"}");
  }
}

/**
 * loop()
 * Die Hauptschleife des Programms. Läuft unendlich oft durch.
 * Hier passiert die eigentliche Arbeit: Befehle prüfen, Messen, Regeln.
 */
void loop() {
  unsigned long currentMillis =
      millis(); // Aktuelle Systemzeit in Millisekunden abrufen

  // 1. Befehle vom PC/Server verarbeiten (z.B. Modus-Umschaltung)
  checkSerialInput();

  // 2. Regelung & Messung (nur alle 2 Sekunden ausführen)
  // Wir nutzen hier "blink without delay" Prinzip, um den Code nicht mit
  // delay() zu blockieren.
  if (currentMillis - previousMillis >= INTERVAL) {
    previousMillis = currentMillis; // Zeitstempel aktualisieren

    // Sensor auslesen: Temperatur und Feuchtigkeit holen
    // Die Funktion gibt true zurück, wenn das Lesen erfolgreich war.
    if (am2315.readTemperatureAndHumidity(&temp, &hum)) {
      sensorFehlerZaehler = 0; // Erfolgreich gelesen -> Fehlerzähler zurücksetzen
      sensorOk = true;
      // Wenn wir gültige Werte haben, berechne die neue
      // Lüfter/Heizungs-Einstellung
      controlFan();
    } else {
      // Sensor-Lesefehler: Zähler erhöhen
      sensorFehlerZaehler++;
      if (sensorFehlerZaehler >= MAX_SENSOR_FEHLER) {
        // Zu viele Fehler hintereinander -> Sicherheitsabschaltung
        // Alle Aktoren aus, um unkontrolliertes Heizen/Kühlen zu verhindern
        heaterStatus = 0;
        currentPwm = 0;
        statusText = "Sensorfehler";
        sensorOk = false;
      }
    }

    // Die berechneten Werte auf die Hardware anwenden
    analogWrite(FAN_PIN, currentPwm); // PWM Signal auf Lüfter-Pin schreiben
    digitalWrite(HEATER_PIN,
                 heaterStatus ? HIGH
                              : LOW); // Relais schalten (1=HIGH=An, 0=LOW=Aus)

    // Den aktuellen Status als JSON an den Server senden
    sendStatus();
  }
}

/**
 * controlFan()
 * Kern-Logik für die Steuerung.
 * Entscheidet basierend auf dem Modus ("Auto" oder "Manual") und den
 * Messwerten, wie Lüfter und Heizung geschaltet werden sollen.
 */
void controlFan() {
  if (currentMode == "Auto") {
    // --- Automatik-Modus ---
    // Zweipunktregelung mit echter Hysterese:
    // Im Totband (tempLow bis tempHigh) wird der vorherige Zustand beibehalten,
    // statt immer alles abzuschalten. Das verhindert ständiges Pendeln.

    // Fall A: Zu Kalt (unter unterem Schwellenwert) -> Heizen
    if (temp < tempLow) {
      heaterStatus = 1;        // Heizung einschalten
      currentPwm = 255;        // Lüfter auf 100%, um warme Luft zu verteilen
      statusText = "Heizen";
      lastAutoAction = "Heizen"; // Zustand merken für Hysterese
    }
    // Fall B: Zu Warm (über oberem Schwellenwert) -> Kühlen
    else if (temp > tempHigh) {
      heaterStatus = 0;         // Heizung aus
      currentPwm = 255;         // Lüfter auf 100% zur Kühlung
      statusText = "Kühlen";
      lastAutoAction = "Kühlen"; // Zustand merken für Hysterese
    }
    // Fall C: Totband (zwischen den Schwellenwerten)
    // Echte Hysterese: Vorherigen Zustand beibehalten
    else {
      if (lastAutoAction == "Heizen") {
        // Kam von unten -> weiter heizen bis oberer Schwellenwert erreicht
        heaterStatus = 1;
        currentPwm = 255;
        statusText = "Heizen";
      } else if (lastAutoAction == "Kühlen") {
        // Kam von oben -> weiter kühlen bis unterer Schwellenwert erreicht
        heaterStatus = 0;
        currentPwm = 255;
        statusText = "Kühlen";
      } else {
        // Erststart oder unbekannter Zustand: nichts tun (Ruhe)
        heaterStatus = 0;
        currentPwm = 0;
        statusText = "Ideal";
      }
    }
  } else if (currentMode == "Manual") {
    // --- Manueller Modus ---
    // Im manuellen Modus wird die Heizung aus Sicherheitsgründen standardmäßig
    // deaktiviert.
    heaterStatus = 0;
    statusText = "Manuell";

    // Je nach Untermodus (SubMode) anders regeln:
    if (manualSubMode == "PWM") {
      // Direkte Steuerung: Der Nutzer gibt den PWM-Wert (0-255) direkt vor.
      currentPwm = manualTargetPwm;
    } else if (manualSubMode == "TEMP") {
      // Einfache P-Regelung (Proportional): Je wärmer es über dem Ziel ist,
      // desto schneller dreht der Lüfter.
      float diff = temp - targetTemp; // Abweichung berechnen

      if (diff <= 0)
        currentPwm = 0; // Wenn kühler als Ziel -> Lüfter aus
      else if (diff >= 5.0)
        currentPwm = 255; // Wenn 5 Grad oder mehr zu warm -> Vollgas
      else
        currentPwm = (int)((diff / 5.0) * 255); // Dazwischen linear skalieren

    } else if (manualSubMode == "HUM") {
      // Feuchtigkeitsregelung: Ähnlich wie Temperatur, aber auf Feuchtigkeit
      // bezogen.
      float diff = hum - targetHum;

      if (diff <= 0)
        currentPwm = 0; // Wenn trockener als Ziel -> Lüfter aus
      else if (diff >= 20.0)
        currentPwm = 255; // Wenn 20% oder mehr zu feucht -> Vollgas
      else
        currentPwm = (int)((diff / 20.0) * 255); // Dazwischen linear skalieren
    }
  }

  // Sicherheits-Begrenzung: Stellen sicher, dass PWM immer zwischen 0 und 255
  // liegt.
  currentPwm = constrain(currentPwm, 0, 255);
}

/**
 * checkSerialInput()
 * Liest Daten von der seriellen Schnittstelle (USB).
 * Erwartet JSON-Befehle, um Einstellungen zu ändern.
 *
 * Beispiele für Befehle:
 * {"mode":"auto"}                                -> Schaltet auf Auto-Modus
 * {"mode":"manual", "sub":"pwm", "val": 100}     -> Manuell, PWM auf 100
 * {"mode":"manual", "sub":"temp", "val": 24.5}   -> Manuell, Ziel-Temp 24.5°C
 * {"thresholds": {"low": 19.0, "high": 23.0}}    -> Schwellenwerte ändern
 */
void checkSerialInput() {
  if (Serial.available() > 0) { // Prüfen, ob Daten da sind
    String input =
        Serial.readStringUntil('\n'); // Eine Zeile bis zum Zeilenumbruch lesen
    input.trim();                     // Leerzeichen entfernen

    if (input.length() == 0)
      return; // Leere Zeilen ignorieren

    // Versuch, den Text als JSON zu interpretieren
    DeserializationError error = deserializeJson(docIn, input);

    if (!error) {
      // Wenn JSON gültig ist, prüfen wir den Inhalt
      if (docIn.containsKey("mode")) {
        String m = docIn["mode"];

        if (m == "auto") {
          currentMode = "Auto"; // Modus auf Auto setzen
        } else if (m == "manual") {
          currentMode = "Manual"; // Modus auf Manuell setzen

          // Wenn wir im Manual Modus sind, erwarten wir "sub" (Untermodus) und
          // "val" (Wert)
          if (docIn.containsKey("sub") && docIn.containsKey("val")) {
            manualSubMode = docIn["sub"].as<String>();
            manualSubMode
                .toUpperCase(); // In Großbuchstaben wandeln (PWM, TEMP, HUM)

            float val = docIn["val"]; // Den Wert auslesen

            // Eingabe-Validierung: Werte auf gültige Bereiche begrenzen,
            // um fehlerhafte oder böswillige Eingaben abzufangen
            if (manualSubMode == "PWM")
              manualTargetPwm = constrain((int)val, 0, 255);
            else if (manualSubMode == "TEMP")
              targetTemp = constrain(val, 15.0, 35.0);
            else if (manualSubMode == "HUM")
              targetHum = constrain(val, 30.0, 80.0);

            // Sofort ein Update auslösen, damit sich das System "schnell"
            // anfühlt
            controlFan();
            analogWrite(FAN_PIN, currentPwm);
            digitalWrite(HEATER_PIN, heaterStatus ? HIGH : LOW);
          }
        }
      }

      // Schwellenwerte zur Laufzeit ändern (für Versuchsreihen)
      // Befehl: {"thresholds": {"low": 19.0, "high": 23.0}}
      if (docIn.containsKey("thresholds")) {
        JsonObject th = docIn["thresholds"];
        if (th.containsKey("low"))
          tempLow = constrain(th["low"].as<float>(), 15.0, 30.0);
        if (th.containsKey("high"))
          tempHigh = constrain(th["high"].as<float>(), 18.0, 35.0);
        // Sicherstellen: unterer Schwellenwert immer kleiner als oberer
        if (tempLow >= tempHigh)
          tempHigh = tempLow + 1.0;
      }
    }
  }
}

/**
 * sendStatus()
 * Erstellt ein JSON-Paket mit allen aktuellen Werten und sendet es über Serial.
 * Dies wird vom Python-Server empfangen und im Dashboard angezeigt.
 */
void sendStatus() {
  docOut.clear(); // JSON-Dokument leeren

  // Aktuelle Messwerte und Status hinzufügen
  docOut["temp"] = temp;        // Temperatur
  docOut["hum"] = hum;          // Feuchtigkeit
  docOut["pwm"] = currentPwm;   // Aktuelle Lüftergeschwindigkeit
  docOut["mode"] = currentMode; // Aktueller Modus

  // Felder für Heizung, Status und Sensor-Zustand
  docOut["heater"] = heaterStatus;   // 1 = Heizung an, 0 = aus
  docOut["status"] = statusText;     // Text z.B. "Heizen", "Kühlen", "Sensorfehler"
  docOut["sensorOk"] = sensorOk ? 1 : 0; // 1 = Sensor OK, 0 = Sensorfehler
  docOut["tempLow"] = tempLow;       // Aktueller unterer Schwellenwert
  docOut["tempHigh"] = tempHigh;     // Aktueller oberer Schwellenwert

  // Wenn wir im manuellen Modus sind, senden wir auch die Zielwerte mit,
  // damit das Dashboard weiß, was eingestellt ist.
  if (currentMode == "Manual") {
    docOut["sub"] = manualSubMode;
    if (manualSubMode == "PWM")
      docOut["target"] = manualTargetPwm;
    else if (manualSubMode == "TEMP")
      docOut["target"] = targetTemp;
    else if (manualSubMode == "HUM")
      docOut["target"] = targetHum;
  }

  // JSON in Text umwandeln und über Serial senden
  serializeJson(docOut, Serial);
  Serial.println(); // Wichtig: Zeilenumbruch am Ende, damit der Empfänger weiß,
                    // dass die Nachricht fertig ist
}
