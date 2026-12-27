# Plan: Bessere Qualität beim Bildschirm-Teilen

Stand: 20.12.2026, Version 0.1.17. Schritt 0 und 1 sind gebaut, noch in keiner Version (siehe
„Ergebnisse“). Die Befunde sind im Code geprüft. NVENC, AMF und Quick Sync sind noch nicht gemessen:
Die Entwicklungs-VM hat keine Grafikkarte.

## Ziel

Stehender Text soll gestochen scharf sein, bewegte Bilder (Spiele, Videos) flüssig, und zwar bei
der Bitrate, die der Server erlaubt (Vorgabe 12 Mbit/s). Zuschauen soll den Prozessor kaum belasten.

## Befunde

1. **Der H.264-Decoder rechnet auf dem Prozessor.** `H264Decoder::Impl::start()` in
   `client/core/h264_codec_windows.cpp` gibt dem Decoder kein D3D11-Gerät. Ohne dieses Gerät rechnet
   der Microsoft-Decoder auf dem Prozessor. „H.264 (Grafikkarte)“ gilt nur beim Senden.
2. **Beim Zuschauer läuft alles auf dem Prozessor:** NV12 → I420 kopieren → BGRA → `QImage`, dann
   skaliert `QPainter` mit `SmoothPixmapTransform` (`client/app/screen_window.cpp`). Das ist bilinear,
   Text wird beim Verkleinern unscharf oder flimmert.
3. **H.264 mit festem CBR, ohne Qualitätseinstellungen.** Bei Bewegung fehlen Bits, bei stehendem
   Bild werden sie verschwendet.
4. **Keine Farbangaben.** Weder Encoder noch Decoder setzen `MF_MT_YUV_MATRIX` oder
   `MF_MT_VIDEO_NOMINAL_RANGE`. Wir rechnen mit BT.709 im eingeschränkten Bereich; ein Treiber, der
   anderes annimmt, zeigt blasse oder verschobene Farben.
5. **VP9 auf der schnellsten Stufe.** `cpu-used` 8 bzw. 9 (`client/core/video_codec.cpp`) kostet
   Schärfe, auch bei 15 Bildern pro Sekunde, wo Zeit für mehr wäre.
6. **Verkleinern.** Voreingestellt ist „bis 1080p“, viele Monitore haben 1440p. Kleiner rechnen
   kostet bei Text mehr Schärfe als jede Encoder-Einstellung.
7. **Farbe in halber Auflösung (4:2:0).** Farbiger Text, etwa rot auf dunkel, bekommt Farbsäume.
8. **Die Bitrate richtet sich nur nach Paketverlust** (über 10 % → 20 % weniger,
   `client/core/screen_engine.cpp`). Ein volles Netz fällt erst auf, wenn Pakete fehlen.

## Ergebnisse von Schritt 0 und 1

Gemessen mit `openspeak-quality` (`client/tests/quality_bench.cpp`) auf der VM, Bildschirm 2560x1440,
Text mit 15 Bildern pro Sekunde. Ein voller Lauf dauert dort 14 Minuten; `--clips`, `--codecs`,
`--sizes` und `--kbps` grenzen ihn ein. PSNR über Rot, Grün und Blau gegen das Original in dessen Größe.

| | vorher | nachher |
|---|---|---|
| Stehender Text nach 1 s, VP9, 4 Mbit/s | 36,9 dB | 46,5 dB |
| Stehender Text nach 3 s, VP9, 4 Mbit/s | 41,7 dB | 49,3 dB |
| 1 s nach dem Scrollen, VP9, 4 Mbit/s | 43,5 dB | 47,7 dB |
| Stehender Text nach 3 s, VP9, 2 Mbit/s | 39,8 dB | 46,2 dB |

- **Verkleinern ist der größte Verlust:** 1440p als 1080p gesendet erreicht selbst ohne Codec nur
  21 dB (SSIM 0,92), in Originalgröße 52 dB. Der Share-Dialog bietet deshalb „Originalgröße (bis 4K)“
  an, voreingestellt für alle, die noch nichts gewählt haben. Auch beim Spiel mit 60 Bildern ist die
  Originalgröße besser (VP9, 12 Mbit/s: 37,0 dB statt 33,5 dB). Kodiert VP9 auf dem Prozessor, kostet
  sie aber Zeit: 1440p mit 60 Bildern braucht auf der VM 26 ms pro Bild, also werden Bilder ausgelassen.
- **Nachschärfen (VP9):** Ein Bild, das sich nicht geändert hat, darf einen feineren Quantizer
  nutzen. Wie fein, richtet sich nach den Bits pro Pixel: Bei zu wenig Bandbreite würden die
  scharfen Bilder so groß, dass beim nächsten Scrollen fast alle Bilder ausfallen (bei 0,5 Mbit/s
  gemessen). Unter 0,2 Bit pro Pixel und Sekunde bleibt es wie bisher.
- **VP9-Stufe:** Der Encoder nimmt die schärfste Stufe, die mit der Bildrate mithält (15 Bilder:
  bis 5, 30: bis 7, 60: bis 8), und wird schneller, sobald ein Bild mehr als 60 % seiner Zeit braucht.
- **Farbiger Text** kommt wegen der halben Farbauflösung (4:2:0) nicht über ~31 dB, auch ohne Codec.
  Die Helligkeit ist fast perfekt (SSIM 0,999). Abhilfe nur mit 4:4:4 (siehe „Später“).
- **H.264:** Farbangaben stehen jetzt im Datenstrom. Ratensteuerung, Qualität/Tempo, Puffer und ein
  Key-Frame nach Stillstand (`refresh`) sind einstellbar (`openspeak-quality --h264 …`, in der App
  `OPENSPEAK_H264_TUNING`), aber nicht verändert. Gemessen auf einer RTX 4080 Super (NVENC über die
  Grafikkarte): Variable Bitrate mit hoher Qualität bringt nichts, ein feinerer Quantizer für stehende
  Bilder wird von NVENC wie vom Software-Encoder ignoriert und ist deshalb wieder entfernt. NVENC ist
  bei bewegtem Text deutlich besser als VP9 (48 statt 42 dB), beim Spiel gleich, bei anfangs
  stehendem Text mit 4 Mbit/s schwächer (42 statt 49 dB), weil es nur 1,4 Mbit/s nutzt.
- **Offen aus Schritt 1:** Vorrang von Auflösung oder Bildrate unter Last. Das braucht eine
  verlässliche Schätzung der Bandbreite und wandert deshalb in Schritt 3.

## Schritte

### Schritt 0: Messen

- Ein Test in `client/tests` spielt feste Clips durch (Text/IDE, Webseite beim Scrollen, Spiel) und
  misst die Qualität (PSNR/SSIM) gegen das Original, je Codec, Bitrate und Auflösung.
- Er läuft auf der VM mit VP9 und dem Software-H.264 von Windows. NVENC, AMF und Quick Sync lassen
  sich nur auf echten Rechnern messen (RTX 4080 Super des Nutzers).

### Schritt 1: Einstellungen

- H.264: Low-Delay-VBR mit Spitzenwert statt CBR, `CODECAPI_AVEncCommonQualityVsSpeed` auf Qualität,
  Farbangaben an Encoder und Decoder (Befund 4).
- Stehendes Bild: einen „Nachschärf“-Frame mit hoher Qualität senden, damit stehender Text nach kurzer
  Zeit scharf ist. Heute wird das Bild nur alle 200 ms wiederholt.
- VP9: Stufe nach Bildrate (15 → 6, 30 → 7, 60 → 8/9), gestützt auf die gemessene Encode-Zeit.
- Share-Dialog: „Originalauflösung“ als Wahl. Bei „Text“ hat die Auflösung Vorrang und unter Last
  sinkt die Bildrate, bei „Spiele“ umgekehrt.

### Schritt 2: Grafikkarte beim Zuschauer

Dekodieren und Zeichnen auf der Grafikkarte, siehe „Immer über die Grafikkarte“ unten. Bringt am
meisten Entlastung und durch einen besseren Skalierfilter auch Schärfe (Befund 2).

Stand (20.12.2026):

- **Zeichnen** (9f94e7b): Bildschirme zeichnet ein `QRhiWidget` mit Direct3D 11. Es wandelt NV12
  in einem Shader um, vergrößert bikubisch und verkleinert mit Mittelwert über die Fläche.
  Beschriftungen und Webcams liegen in einem durchsichtigen Widget darüber. Fällt die Grafikkarte
  aus, zeichnet wieder `QPainter`.
- **Dekodieren**: Der H.264-Decoder bekommt ein eigenes D3D11-Gerät. Seine Bilder kopiert er in
  Texturen, die das Gerät von Qt öffnen kann (NT-Handle, Keyed Mutex), und Qt kopiert sie auf der
  Karte in eine eigene NV12-Textur. Kann die Karte nicht dekodieren oder nicht teilen, geht alles
  über den Prozessor wie bisher. Beides hängt an „Grafikkarte verwenden“.
- Auf der VM getestet: Teilen der Texturen, Öffnen auf einem zweiten Gerät, Zeichnen daraus. Der
  Decoder selbst lehnt die Grafikkarte der VM ab; ob er auf echter Hardware Bilder auf der Karte
  liefert, zeigt erst der RTX-PC (im Log: „screens: decoding H.264 on the graphics card“).
- Erster Test auf echter Hardware (21.12.2026): RTX 4080 Super teilt mit NVENC, ein Laptop mit
  Intel HD 630 schaut zu. Nur Prozessor: 12–18 % Last, ruckelt, weniger scharf. Mit Grafikkarte:
  1,5–3 % Last, deutlich flüssiger und schärfer.

### Schritt 3: Netz

- Die Bitrate soll schon auf wachsende Verzögerung reagieren, ähnlich wie WebRTCs Transport-wide CC,
  nicht erst auf Verlust.
- Große Key-Frames vermeiden: Intra-Refresh, wo der Treiber ihn anbietet.

### Später

- 4:4:4 für Text: VP9 Profil 1, nur auf dem Prozessor.
- AV1: kodieren ab RTX 40, Arc und RDNA3, dekodieren ab RTX 30. Bei 0.1.3 nicht gewählt.

## VP9 und H.264

| | VP9 (heute auf dem Prozessor, libvpx) | H.264 (heute auf der Grafikkarte, Media Foundation) |
|---|---|---|
| **Vorteile** | ca. 20–40 % weniger Bitrate bei gleicher Qualität; eigener Modus für Bildschirminhalte (`TUNE_CONTENT_SCREEN`), Text bleibt schärfer; überall gleich: Windows N, Linux, VM; jede Einstellung in unserer Hand; frei von Lizenzgebühren; 4:4:4 möglich (Profil 1) | kodieren auf praktisch jeder Grafikkarte seit ca. 2012 (NVENC, AMF, Quick Sync); kaum Prozessorlast, wichtig neben Spielen; geringe Verzögerung; dekodieren in Hardware überall |
| **Nachteile** | 1440p60 kostet mehrere Kerne; auf der schnellsten Stufe deutlich unschärfer; kodieren in Hardware nur bei Intel, nicht bei NVIDIA oder AMD | braucht mehr Bitrate für dieselbe Schärfe; Media Foundation zeigt nur wenige Einstellungen; Qualität je Hersteller verschieden (AMD bei H.264 oft schwächer); fehlt in Windows N; Patente: der Codec kommt von Windows, unter Linux wäre OpenH264 nötig; 4:4:4 nur bei NVENC und nicht über Media Foundation; Hardware-Grenzen (oft höchstens 4096 px breit) |

VP9 liefert pro Bit das schärfere Bild, H.264 das günstigere. Bei 12 Mbit/s sieht H.264 aus NVENC
für Spiele gut aus; bei Text zeigt sich der Abstand eher.

## Immer über die Grafikkarte

### Senden

Größtenteils vorhanden: Capture → `GpuConverter` → NV12-Textur → Encoder
(`client/core/gpu_frame_windows.hpp`). Es fehlen Laptops mit zwei Grafikkarten: Hängt der Bildschirm
an der iGPU und sitzt NVENC auf der dGPU, fällt der Code heute auf normalen Speicher zurück
(`cardFailed` in `client/core/screen_engine.cpp`). Nötig wäre eine geteilte Textur mit Keyed Mutex
zwischen den Karten.

### Empfangen

1. **Decoder:** D3D11-Gerät übergeben (`MFT_MESSAGE_SET_D3D_MANAGER`), damit er Texturen statt
   Speicher liefert. Das Gerät muss für mehrere Threads geschützt sein (`ID3D10Multithread`).
2. **ScreenEngine:** Der `Viewer`-Callback liefert heute `VideoFrame`; er muss auch `GpuFrame` liefern
   können, wie beim Senden.
3. **Zeichnen:** `ScreenWindow` zeichnet mit `QPainter`. Nötig ist eine D3D11-Fläche, ein eigenes
   natives Fenster mit Swapchain oder Qts `QRhiWidget`. NV12 → RGB und Skalieren im Shader, bikubisch
   oder Lanczos.
4. **Was darüber gemalt wird:** „Warte auf das Bild…“, Sprecher-Ansicht, Webcam-Bild-im-Bild, gedrehte
   und gespiegelte Kameras. Entweder ebenfalls in D3D oder darübergelegt.
5. **Webcams** laufen über dieselbe Engine und ziehen mit um.
6. **`ScreenWindow::picture()`** braucht ein Auslesen von der Karte, nur bei Bedarf.
7. **Gerät verloren** (Treiber-Update, TDR, abgestürztes Spiel): alles neu aufbauen.
8. **Grenzen der Hardware:** Höchstzahl gleichzeitiger Decoder-Sitzungen und Höchstauflösung, wichtig
   bei mehreren gleichzeitig angesehenen Bildschirmen.

### Was „immer“ kostet

- Ohne Prozessor-Weg können Windows N, RDP-Sitzungen, VMs und Rechner ohne passende Grafikkarte nicht
  mehr teilen oder zuschauen. Die automatischen Tests auf der Entwicklungs-VM entfallen.
- Die Regel „kann einer kein H.264, bekommen alle VP9“ fällt weg. Wer nicht dekodieren kann, sieht
  nichts: Der Server leitet nur weiter und wandelt nicht um.
- Die Einstellung „Grafikkarte verwenden: Aus“ entfällt.
- Linux bräuchte VA-API oder NVENC; damals zurückgestellt, seit dem 27.12.2026 da (siehe
  [linux-plan.md](linux-plan.md)).

### Empfehlung

Die Grafikkarte überall zum Standard machen, auch beim Dekodieren und Zeichnen, und VP9 auf dem
Prozessor als Rückfall behalten. Der Umbau ist fast derselbe, aber kein Rechner verliert das
Bildschirm-Teilen.

## Reihenfolge

Schritt 0 und 1 zuerst (klein, sofort sichtbar), dann Schritt 2, dann Schritt 3. Jeder Schritt wird
auf einer echten Grafikkarte geprüft, bevor er in eine Version kommt.
