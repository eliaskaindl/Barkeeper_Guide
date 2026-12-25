# Barkeeper Guide V2.0
**Präzisions-Mischassistent & Smart Home Bar**  
*Elias Kaindl – Elektronik und Informationstechnologie Dual, 3. Semester*

---

## 1. Ausgangslage und Zielsetzung
Im vergangenen Semester wurde mit dem **Barkeeper Guide V1.0** ein digitaler Mischassistent entwickelt, der Anwender über ein **I2C-LCD-Display** (mit `3,3 V ↔ 5 V`-Pegelwandler und Kontrast-Potentiometer), Taster und eine LED-Matrix durch Cocktailrezepte führte und die Dosierung mithilfe eines externen HX711-Waagenmoduls überwachte.

**Ziel von V2.0** ist die Vereinfachung der Bedienung sowie der Umstieg auf die interne ADC-Auswertung:
1. **Ablösung des HX711-Moduls** durch ein vorgegebenes analoges Front-End (`INA155` / `AD8041`) mit direkter Auswertung über den internen ADC des ESP32-C3.
2. **Entfall von Display, Pegelwandler & Tastern zugunsten einer Web-App:** Aufbau eines lokalen WLAN-Access-Points inklusive Captive Portal und integriertem HTTP-Webserver zur mobilen Steuerung und Einkaufsplanung ohne externe Infrastruktur.

---

## 2. Systemarchitektur & Hardware-Aufbau

### A. Analoges Front-End
- **Wägezelle (DMS-Vollbrücke):** Wandelt die Gewichtskraft in eine differenzielle Brückenspannung im Millivoltbereich um.
- **Vorverstärkung (`INA155`):** Instrumentenverstärker zur rauscharmen Verstärkung des differenziellen Brückensignals mit Gleichtaktunterdrückung.
- **Pegelanpassung (`AD8041`):** Nachgeschalteter Operationsverstärker zur Skalierung des Signals auf den Eingangsspannungsbereich des Mikrocontrollers.
- **Digitalisierung (`ESP32-C3`):** Das analoge Ausgangssignal (`amp_out`) wird direkt an `GPIO 3` (`ADC1_CH3`, `ADC_BITWIDTH_DEFAULT` / 12-Bit, `ADC_ATTEN_DB_12`) eingelesen.

### B. Pinbelegung & Peripherie
| Komponente                    | Schnittstelle / Pin   | Funktion / Hinweis                                                        |
| :---------------------------- | :-------------------- | :------------------------------------------------------------------------ |
| **Analoges Waagen-Front-End** | `GPIO 3` (`ADC1_CH3`) | Analogsignal (`amp_out`), genutzter Bereich: `~2170–3294 ADC` (`0–500 g`) |
| **LED-Matrix / -Ring**        | `-`                   | Echtzeit-Füllstandsanzeige & Status-Feedback                              |
| **WLAN-Modul (ESP32-C3)**     | `2,4 GHz` Soft-AP     | Lokales WLAN (`192.168.4.1`) + DNS-Captive-Portal (`captive_portal.c`)    |

---

## 3. Digitale Signalverarbeitung & Kalibrierung (`Scale.c`)
Anders als ein externer 24-Bit-Sigma-Delta-Wandler (HX711) teilt sich der interne 12-Bit-ADC des ESP32-C3 die `3,3-V`-Versorgungsschiene mit dem `2,4-GHz`-WLAN-Transceiver. Bei aktivem Soft-AP und HTTP-Polling treten ohne Filterung Störspitzen von **`[±5–10 g]`** auf (wahrscheinliche Ursache: Stromspitzen der WLAN-Sendebursts auf der gemeinsamen Versorgungsschiene bzw. Einkopplung; nicht per Oszilloskop verifiziert).

Da am Board selbst keine Hardware-Änderung vorgenommen wurde, durchläuft jeder Messwert eine **vierstufige Filter-Pipeline**. Die Hauptschleife pausiert nach jedem Durchlauf `10 ms` (`vTaskDelay(pdMS_TO_TICKS(10))`), wodurch inklusive `1,92 ms` Oversampling-Wartezeit eine effektive Zykluszeit von **`≥ 11,92 ms`** (maximal `< 84 Hz`, real etwas darunter inkl. ADC-Auslesezeit) entsteht:

1. **Burst-Oversampling (`64×`):** `scale_read_raw()` mittelt 64 ADC-Samples im Abstand von `30 µs` (`1,92 ms` reine Wartezeit), um hochfrequentes Rauschen zu dämpfen.
2. **5er-Medianfilter (`get_median5()`):** Ein gleitendes 5-Werte-Fenster (`med_buf[5]`) verwirft einzelne Ausreißer-Spitzen vollständig, bevor sie den Tiefpass erreichen.
3. **Adaptiver EMA-Tiefpassfilter:**
   - Bei schnellen Lastwechseln (`|Δm| > 18 g`, z. B. Glas aufstellen oder abnehmen) zieht der Filter mit $\alpha = 0{,}50$ deutlich schneller nach (Restfehler halbiert sich pro Zyklus).
   - Im Ruhe- und Einschenkbetrieb glättet ein starker Tiefpass ($\alpha = 0{,}06$) den Verlauf.
4. **Nullpunkt-Totzone (`±2,5 g`) & TX-Power-Begrenzung:** Rückgabewerte mit `|m| < 2,5 g` werden auf `0,0 g` geklemmt (der interne Filterzustand `filtered_weight` bleibt dabei bewusst erhalten, damit langsames Eingießen nicht unterdrückt wird). Zusätzlich begrenzt `esp_wifi_set_max_tx_power(40)` (`40 × 0,25 dBm = 10 dBm`) in `app_main()` nach `start_wlan_hotspot()` die WLAN-Sendeleistung.

**Kalibrierungsdaten (`Waage_Kalibrierung_Vorlage.xlsx`):**
- **Kalibrierungsfaktor:** `const float SCALE_FACTOR = 2.236f;` (ADC-Schritte pro Gramm)
- **Datenbasis:** Lineare Regression über 8 Messstufen von **`0–500 g`** (`Nr. 1–7` aufsteigend + `Nr. 11` nach Entlastung auf `0 g`), Bestimmtheitsmaß **`R² = 0,9996`**, Achsenabschnitt `2177,4 ADC`. Die ADC-Werte wurden aus geloggten Gramm-Mittelwerten (bisheriger Faktor `2,08`, `ADC_ZERO = 2190`) zurückgerechnet.
- **Nullpunktabgleich:** `scale_tara()` mittelt 25 Zyklen im `10-ms`-Abstand (`25 × 64 = 1600` Einzelmessungen, mindestens `~298 ms` Laufzeit), speichert `adc_offset` und setzt die Filterpuffer zurück (`scale_auto_tara()` ist ein Alias auf `scale_tara()`).

---

## 4. Software-Architektur & Zustandsmaschine (`barkeeperguide_main.c`)
Die Ablaufsteuerung ist als Finite State Machine (`AppState`, `current_state`) mit **`10-ms`-Pause** (`vTaskDelay`) zwischen den Durchläufen implementiert. Die Rezepte liegen in einem `struct`-Array (`drinks[]` in `recipes.h`).

**Zustandsablauf** *(Nummerierung entspricht dem `enum AppState` im Code / dem Feld `st` in `/status`)*:
1. `STATE_START (0)` → Hardware-Initialisierung (`init_matrix()`, `init_scale()`), Boot-Tarierung (`scale_auto_tara()`) und direkter Übergang in `STATE_MENU`.
2. `STATE_MENU (2)` → Wartet auf eine Bestellung (`bestellter_drink > 0`) aus der Web-App, setzt Flags/Faktor zurück und wechselt in `STATE_ICE_OPTION`.
3. `STATE_ICE_OPTION (3)` → Auswahl *Ohne Eis* (`opt=1`, Faktor bleibt `1.0`) oder *Mit Eis* (`opt=2`, Faktor wird erst nach dem Eis-Wiegen berechnet); Übergang in `STATE_PLACE_GLASS`.
4. `STATE_PLACE_GLASS (1)` → Erkennt ein Glas (`> 40 g`), wartet auf `80` ruhige Zyklen (`|Δm| < 2,0 g`, real **`≥ 0,95 s`** bei `≥ 11,92 ms` Zykluszeit), tariert das Glasgewicht auf `0,0 g` und verzweigt je nach `use_ice` in `STATE_ADD_ICE` oder direkt in `STATE_POURING`.
5. `STATE_ADD_ICE (7)` → Sendet das Live-Gewicht des Eises an die Web-App. Nach Bestätigung (`Eis drin - Mixen starten` → `/skip`) misst `confirm_ice_and_calculate_factor()` `25` Zyklen lang das eingeschwungene Eisgewicht, berechnet anhand **`MAX_GLASS_VOLUME = 300,0 g`** (Vereinfachung `1 ml ≈ 1 g`) und dem Eis-Verdrängungsfaktor **`1,1`** (`≈ 1 / 0,917`) das freie Volumen (`available_space = 300 - ice_weight * 1.1`), skaliert alle Zutaten proportional (`recipe_scale_factor` geklemmt auf **`[0,1; 1,0]`**), tariert Glas + Eis auf `0,0 g` und startet `STATE_POURING`.
6. `STATE_POURING (4)` → Überwacht die aktuelle Zutat gegen `target_weight * recipe_scale_factor`, aktualisiert die LED-Fortschrittsanzeige alle `5` Zyklen (`≥ 60 ms`, **`< 17 Hz`**) und schaltet nach `15` stabilen Zyklen über Ziel (`≥ 179 ms`) – bzw. sofort bei `/skip` – weiter. Zwischen zwei Zutaten erfolgt eine Pause (`1000 ms`), `scale_tara()` und eine weitere Pause (`500 ms`).
7. `STATE_FINISHED (5)` → Grünes Fertig-Feedback über die LEDs (`3 s` bei `USE_SCALE == 1`, `1 s` in Simulation) und Meldung *„Cheers!“* in der Web-UI.
8. `STATE_WAIT_REMOVE (6)` → Erkennt die Entnahme des Glases (`< -25,0 g` über `15` Zyklen, `≥ 179 ms`), wartet `1,5 s`, tariert neu und kehrt in `STATE_MENU` zurück.

**Globale Steuerbefehle vor dem `switch`-Block:**
- **Not-Aus (`cancel_requested` / `/cancel`):** Setzt LEDs, Flags, Zähler und Eis-/Rezeptfaktor zurück, tariert bei `USE_SCALE == 1` neu und springt in `STATE_MENU` (Button im Menü ausgeblendet).
- **Skip (`skip_requested` / `/skip`):** Überspringt den aktuellen Schritt in `STATE_PLACE_GLASS`, `STATE_ADD_ICE` (Bestätigungs-Trigger mit Doppelklick-Schutz), `STATE_POURING`, `STATE_FINISHED` und `STATE_WAIT_REMOVE`.

**Simulationsmodus (`#define USE_SCALE`):**  
Mit `USE_SCALE == 1` (Standard im Repository) läuft die echte Waage. Mit `0` entfällt die Waagen-Initialisierung: `fake_weight` steigt in `STATE_POURING` um `0,15 g` pro Zyklus (`~15 g/s`), Glas-Aufstellen/Entnehmen lösen nach `201` bzw. `401` Zyklen (`~2 s` / `~4 s`) oder per `/skip` aus. *(Hinweis: In `STATE_ADD_ICE` bleibt `fake_weight` im Simulationsmodus bei `0,0 g`.)*

---

## 5. Web-App & Party-Planer (`webserver.c`)
- **Autarker Betrieb & Captive Portal:** Der ESP32-C3 öffnet einen eigenen WLAN-Hotspot inklusive DNS-Server (`captive_portal.c`) und `404 → 302`-Weiterleitung auf `http://192.168.4.1/`.
- **iOS-CNA-Erkennung:** Erkennt das eingeschränkte iOS-Captive-Popup (`CaptiveNetworkSupport`) und blendet einen Hinweis-Banner samt **`x-safari-`-Button** sowie URL-Kopier-Fallback ein.
- **Live-Mix-Ansicht:** Pollt alle `500 ms` `/status` (`JSON`, `UTF-8`) und zeigt Drink, Zutat, Fortschrittsbalken und Live-Gewicht an.
- **Party-Planer (Einkaufslisten-Rechner):** Lädt die Rezeptdatenbank einmalig über `/api/recipes` (`7` Rezepte: Aperol Spritz, Sarti Spritz, Screwdriver, Moscow Mule, Gin Tonic, Gin Fizz, Cuba Libre), bietet Mengenwahl (`-5 / - / + / +5`), abhakbare Einkaufsliste, Reset (*„Alle löschen“*) und Export in die Zwischenablage (`document.execCommand('copy')` für `http://` ohne HTTPS, mit `alert()`-Fallback). Hinterlegte Flaschengrößen: `Prosecco` (`750 ml`), `Mineralwasser` / `Orangensaft` / `Tonic Water` / `Cola` (`1000 ml`), `Ginger Beer` (`500 ml`), `Limettensaft` (`200 ml`), Fallback für sonstige Zutaten `700 ml`.

### HTTP-Endpunkte *(zur Übersicht vereinfacht als `GET`-Routen umgesetzt)*
| Route              | Methode | Beschreibung                                                                     |
| :----------------- | :------ | :------------------------------------------------------------------------------- |
| `/`                | `GET`   | Liefert die HTML/CSS/JS-Weboberfläche (Chunked Transfer, UTF-8)                  |
| `/status`          | `GET`   | JSON-Status (`st`, `dn`, `in`, `cw`, `tw`) für das `500-ms`-Live-Polling         |
| `/api/recipes`     | `GET`   | Rezeptdatenbank als JSON (`id`, `name`, `ingredients[{name, weight}]`)           |
| `/make?drink=<id>` | `GET`   | Bestellt den gewählten Cocktail (`id` = `1..NUM_DRINKS`)                         |
| `/ice?opt=<1\|2>`  | `GET`   | Setzt die Eis-Option (`1` = ohne Eis, `2` = mit Eis)                             |
| `/skip`            | `GET`   | Bestätigt die Eiszugabe (`STATE_ADD_ICE`) bzw. überspringt den aktuellen Schritt |
| `/cancel`          | `GET`   | Löst den globalen Abbruch aus und kehrt in `STATE_MENU` zurück                   |
| *(404-Fallback)*   | `GET`   | `302 Found` auf `http://192.168.4.1/` für das Captive Portal                     |

---

## 6. Validierung & Messergebnisse
- **Kalibrierreihe (`0–500 g`, `n = 8` Stufen):** Linearitätsmaß **`R² = 0,9996`**, mittleres Signalrauschen **`±3,15 g`** (Min `±1,92 g`, Max `±4,565 g`, `σ = 1,14 g`).
- **Nullpunkt-Drift:** Zwischen Leerlauf `Nr. 1` (`−3,37 g` / `2183 ADC`) und `Nr. 11` nach der `500-g`-Belastung (`−9,71 g` / `2170 ADC`) trat ein Drift von **`−6,34 g`** (`−13,2 ADC`) auf – ein wesentlicher Grund für das automatische Tarieren vor jeder Zutat.
- **Ruhewert nach Boot-Tarierung:** `0,0 g` (keine Fehlauslösungen durch WLAN-Polling).
- **Glaserkennung:** Referenzglas (`237 g` real) wird mit `~241 g` erkannt (`+4 g`, **`+1,69 %`** Abweichung) und auf `0,0 g` tariert.
- **Zutatendosierung:** Testlauf mit `180 g` Sollmenge ergab `425 g` Gesamtgewicht (`184 g` Netto-Füllmenge; `+4 g`, **`+2,22 %`** Abweichung) – bedingt durch eine Kombination aus Nachlauf beim Gießen und verbleibender Mess-/Kalibrierabweichung.

---

## 7. Bekannte Einschränkungen & Ausblick
- **Gehäuse & Störkopplung:** Aktuell offener Versuchsaufbau (nächster Schritt: 3D-Druck-Gehäuse). Software-Filter dämpfen das WLAN-Rauschen zuverlässig; eine Hardware-Entkopplung der ADC-Versorgung bzw. ein externer ADC würde die Ursache sauberer beheben.
- **Kalibrierung & Hysterese:** ADC-Werte in der Excel-Auswertung wurden aus Gramm-Anzeigen zurückgerechnet; Entlastungsstufen (`300 / 150 / 80 g`) fehlen noch. Zudem setzt die Eis-Volumenkompensation vereinfacht `1 ml ≈ 1 g` an.
- **Software-Robustheit (bewusst schlank gehaltener Prototyp):**
  - `scale_tara()` meldet bei `valid_measurements == 0` dennoch Erfolg und setzt `adc_offset = 0`.
  - Kein Mutex für `web_drink_name`/`web_ing_name` zwischen Main- und HTTP-Task; kein JSON-/HTML-Escaping für dynamische Rezeptnamen; `/make` und `/ice` ohne strenge Bereichsprüfung.
  - `static`-Entprellzähler in den State-Handlern werden bei `/cancel` nicht zurückgesetzt; während der Pausen zwischen zwei Zutaten (`~1,8 s`) reagieren `/cancel` und `/skip` verzögert.
  - Der `/status`-Poller läuft auch bei geöffnetem Party-Planer im Hintergrund weiter.

