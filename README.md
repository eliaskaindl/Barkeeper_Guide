# Barkeeper Guide V2.0
**Präzisions-Mischassistent & Smart Home Bar**  
*Elias Kaindl – Elektronik und Informationstechnologie Dual, 3. Semester*

---

## 1. Ausgangslage und Zielsetzung
Im vergangenen Semester wurde mit dem **Barkeeper Guide V1.0** ein digitaler Mischassistent entwickelt, der Anwender über ein OLED-Display und eine LED-Matrix schrittweise durch Cocktailrezepte führt und die Dosierung mithilfe eines HX711-Waagenmoduls überwacht.

**Ziel von V2.0** ist die Professionalisierung des Gesamtsystems auf Hardware- und Softwareebene:
1. **Ablösung des HX711-Moduls** durch ein eigenentwickeltes analoges Front-End (Custom PCB) mit direkter Auswertung über den internen ADC des ESP32-C3.
2. **Autarke Netzwerkanbindung & Web-App:** Aufbau eines lokalen WLAN-Access-Points inklusive Captive Portal und integriertem HTTP-Webserver zur mobilen Steuerung und Einkaufsplanung ohne externe Infrastruktur.

---

## 2. Systemarchitektur & Hardware-Aufbau

### A. Analoges Front-End (Custom PCB)
* **Wägezelle (DMS-Vollbrücke):** Wandelt die Gewichtskraft in eine differenzielle Brückenspannung im Millivoltbereich um.
* **Vorverstärkung (`INA155`):** Ein Instrumentenverstärker verstärkt das differenzielle Brückensignal rauscharm und unterdrückt Gleichtaktstörungen.
* **Pegelanpassung (`AD8041`):** Ein nachgeschalteter nicht-invertierender Operationsverstärker skaliert das Signal auf den Eingangsspannungsbereich des Mikrocontrollers.
* **Digitalisierung (`ESP32-C3`):** Das analoge Ausgangssignal (`amp_out`) wird direkt an `GPIO 3` (`ADC1_CH3`, 12-Bit Auflösung, `12 dB` Dämpfung) eingelesen.

### B. Pinbelegung & Peripherie
| Komponente                    | Schnittstelle / Pin   | Funktion                                          |
| :---------------------------- | :-------------------- | :------------------------------------------------ |
| **Analoges Waagen-Front-End** | `GPIO 3` (`ADC1_CH3`) | Analoger Messwert (`0–3,3 V`)                     |
| **LED-Matrix / LED-Ring**     | `Leds.c` (Data-Pin)   | Echtzeit-Füllstandsanzeige & Status-Feedback      |
| **WLAN-Modul (ESP32-C3)**     | `2,4 GHz` Soft-AP     | Lokales WLAN (`192.168.4.1`) + DNS-Captive-Portal |

---

## 3. Digitale Signalverarbeitung & Kalibrierung (`Scale.c`)
Anders als ein externer 24-Bit-Sigma-Delta-Wandler (HX711) teilt sich der interne 12-Bit-ADC des ESP32-C3 die `3,3-V`-Versorgung mit dem `2,4-GHz`-WLAN-Transceiver. Sendebursts während aktiver Smartphone-Abfragen erzeugen ohne Filterung Störspitzen von `±3 g` bis `±5 g`.

Um diese Störungen rein softwareseitig ohne Eingriff in die Hardware zu eliminieren, durchläuft jeder Messwert eine **vierstufige Filter-Pipeline** (`100 Hz` Abtastrate im `10-ms`-Haupttakt):

1. **Burst-Oversampling (`64×`):** Pro Messzyklus werden 64 ADC-Samples im Abstand von `30 µs` (`~1,92 ms` Messfenster) gemittelt, um hochfrequente Einkopplungen zu glätten.
2. **5er-Medianfilter:** Ein gleitendes 5-Werte-Fenster verwirft einzelne Ausreißer-Spitzen vollständig, bevor sie den Tiefpass erreichen.
3. **Adaptiver EMA-Tiefpassfilter:**
   * Bei schnellen Lastwechseln (`|Δm| > 18 g`, z. B. Glas aufstellen oder abnehmen) zieht der Filter mit $\alpha = 0{,}50$ verzögerungsfrei nach.
   * Im Ruhe- und Einschenkbetrieb glättet ein starker Tiefpass ($\alpha = 0{,}06$) den Verlauf.
4. **Nullpunkt-Totzone (`±2,5 g`) & TX-Power-Begrenzung:** Minimales Restrauschen im Leerlauf wird auf `0,0 g` geklemmt; zusätzlich begrenzt `esp_wifi_set_max_tx_power(40)` (`10 dBm`) die Stromspitzen auf der Versorgungsschiene.

**Kalibrierungsdaten:**
* **Kalibrierungsfaktor:** `SCALE_FACTOR = 2.236f` (ADC-Schritte pro Gramm, linear verifiziert bis `> 500 g`)
* **Nullpunktabgleich:** Automatisches Tarieren beim Systemstart (`scale_auto_tara()`) sowie vor jeder einzelnen Zutat (`scale_tara()`).

---

## 4. Software-Architektur & Zustandsmaschine (`barkeeperguide_main.c`)
Die Ablaufsteuerung ist als deterministische Finite State Machine (`AppState`) mit `10-ms`-Zykluszeit implementiert:

1. `STATE_START` $\rightarrow$ Hardware-Initialisierung, Boot-Tarierung und Übergang ins Hauptmenü.
2. `STATE_MENU` $\rightarrow$ Warten auf Rezeptauswahl über die Web-App.
3. `STATE_ICE_OPTION` $\rightarrow$ Auswahl *Ohne Eis* (`Faktor 1.0`) oder *Mit Eis* (`Faktor 0.8` zur Volumenkompensation).
4. `STATE_PLACE_GLASS` $\rightarrow$ Erkennt ein aufgestelltes Glas (`> 40 g`), wartet auf `800 ms` mechanischen Stillstand (`|Δm| < 2,0 g`) und tariert das Glasgewicht automatisch auf `0,0 g`.
5. `STATE_POURING` $\rightarrow$ Überwacht das Einschenken der aktuellen Zutat, steuert den LED-Fortschrittsbalken (`20 Hz`) und schaltet nach `150 ms` stabilem Erreichen des Zielgewichts zur nächsten Zutat weiter (inklusive automatischem Tarieren).
6. `STATE_FINISHED` $\rightarrow$ Visuelle Fertigmeldung über LEDs und Web-UI (`3 s`).
7. `STATE_WAIT_REMOVE` $\rightarrow$ Erkennt die Entnahme des Glases (`< -25 g` über `150 ms`), nullt die Waage erneut und kehrt in `STATE_MENU` zurück.

Zusätzlich steht in allen aktiven Zuständen ein globaler **Not-Aus (`/cancel`)** zur Verfügung, der LEDs, Zähler und Web-Variablen sofort zurücksetzt.

---

## 5. Web-App & Party-Planer (`webserver.c`)
* **Autarker Betrieb:** Der ESP32-C3 öffnet einen eigenen WLAN-Hotspot inklusive DNS-Server (`captive_portal.c`), der HTTP-Anfragen automatisch auf `http://192.168.4.1/` umleitet.
* **Live-Mix-Ansicht:** Pollt alle `500 ms` den Zustand über `/status` (`JSON`, `UTF-8`) und zeigt aktuelle Zutat, Zielmenge und Live-Gewicht an.
* **Party-Planer (Einkaufslisten-Rechner):** Summiert die benötigten Zutatenmengen (`ml`) für beliebig viele geplante Drinks, berechnet automatisch die erforderliche Flaschenanzahl anhand hinterlegter Standard-Gebindegrößen (z. B. `750 ml` Prosecco, `1000 ml` Mineralwasser/Säfte) und bietet eine Exportfunktion für die Zwischenablage sowie einen Reset-Button (*„Alle löschen“*).

### HTTP-Endpunkte
| Route              | Methode | Beschreibung                                                       |
| :----------------- | :------ | :----------------------------------------------------------------- |
| `/`                | `GET`   | Liefert die HTML/CSS/JS-Weboberfläche (Chunked Transfer, UTF-8)    |
| `/status`          | `GET`   | JSON-Status (`st`, `dn`, `in`, `cw`, `tw`) für das Live-Polling    |
| `/api/recipes`     | `GET`   | Gibt die gesamte Rezeptdatenbank als JSON für den Party-Planer aus |
| `/make?drink=<id>` | `GET`   | Startet die Zubereitung des gewählten Cocktails                    |
| `/ice?opt=<1\|2>`  | `GET`   | Setzt die Eis-Option (`1` = ohne Eis, `2` = mit Eis)               |
| `/skip`            | `GET`   | Überspringt den aktuellen Schritt (Test-/Demo-Modus)               |
| `/cancel`          | `GET`   | Bricht den laufenden Vorgang sofort ab und kehrt ins Menü zurück   |

---

## 6. Validierung & Messergebnisse
* **Ruhewert nach Boot-Tarierung:** `0,0 g` (keine Fehlauslösungen durch WLAN-Polling)
* **Glaserkennung:** Referenzglas (`237 g` real) wird nach `800 ms` Einschwingzeit zuverlässig mit `~241 g` erkannt (`< 2 %` Abweichung) und auf `0,0 g` tariert.
* **Zutatendosierung:** Testlauf mit `180 g` Sollmenge ergab `425 g` Gesamtgewicht (`184 g` Netto-Füllmenge; Abweichung `< 2,5 %`, bedingt durch Nachlauf beim Gießen).

---

## 7. Build & Inbetriebnahme (ESP-IDF)
1. Repository klonen und in das Projektverzeichnis wechseln.
2. ESP-IDF-Umgebung aktivieren (getestet mit **ESP-IDF v5.x**, Target `esp32c3`):
   ```bash
   idf.py set-target esp32c3
   idf.py build flash monitor