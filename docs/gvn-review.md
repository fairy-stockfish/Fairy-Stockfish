# Review und Tests der generischen Variantennetze (GVN)

Geprüft wurde der Diff `9e8f0a79..16703892` (Branch `claude/vigilant-maxwell-q7t825`,
„Add generic variant networks (GVN) and a trainer library“) samt Trainer-Bibliothek,
Trainer (variant-nnue-pytorch) und Datengenerator (variant-nnue-tools, jeweils gleicher
Branchname). Die Fixes liegen auf dem Branch `claude/gvn-review-1796400843`, je Befund
ein Commit mit Test bzw. Reproduktion, formatiert mit clang-format 20 (wie in CI).

Umgebung: 4 CPUs (AVX-512), keine GPU, GCC 13.3, Python 3.13, torch (CPU).

## Zusammenfassung

* **Alte Netze bleiben bitidentisch.** 130 der 145 im Wiki verlinkten Netze laden
  (largeboards-Build), 104 im Build ohne largeboards. Für alle liefern Basis
  (`9e8f0a7`) und neuer Stand identische `bench`-Knotenzahlen – sowohl mit dem
  ursprünglichen Diff (`1670389`) als auch mit den Fixes dieses Reviews. Die übrigen
  15 Netze laden weder in der Basis noch im neuen Stand (s. u.). Klassische
  `bench`-Signaturen sind für x86-64, sse41-popcnt, bmi2, avx2 und avx512 identisch,
  ebenso 12 alte Netze über x86-64/avx2/avx512.
* **Keine Abstürze/Sanitizer-Befunde in der Engine** (ASan+UBSan: `bench`, `bench`
  mit 9 GVN-Netzen, 91 kaputte GVN-Netze, 116 Netze für falsche Varianten).
* **8 Befunde gefixt**, davon 4 mit Auswirkung auf das Training von GVN-Netzen
  (unterschiedliche Features im Training und in der Engine bzw. verworfene Daten),
  ein Speicherfehler (Stack-Überlauf durch präparierte Trainingsdaten) und eine
  Data Race im Batch-Stream. Der Overhead des NnueState-Snapshots in `do_move` ist
  vernachlässigbar (perft ~1–6 %, Suche im Rauschen).
* Der inkrementelle Selbsttest wurde erweitert (Indexbereich, FEN-Roundtrip,
  FEN-Validierung) und um einen Symmetrietest ergänzt; nach den Fixes laufen beide
  für **alle 264 Varianten** (121 eingebaute + 143 aus `variants.ini`) mit 50
  bzw. 5 Optionskombinationen fehlerfrei.

## Befunde und Fixes

| # | Schweregrad | Befund | Commit |
|---|---|---|---|
| 1 | hoch | Trainer-Lib: präparierte/kaputte FENs in `.fsf` → Stack-Überlauf, Datenmüll | `1bc5644` |
| 2 | niedrig | Inkrementelle Updates erzeugen Hand-Features ohne Pocket-Features | `e71f2ce` |
| 3 | hoch (Trainingsqualität) | S-Chess: abgelaufene Gates unterscheiden sich zwischen Spiel und FEN | `87b15d5` |
| 4 | hoch (Trainingsqualität) | loop/chessgi: Promoted-Block, aber FEN kennt keine Promotion | `6d94a9d` |
| 5 | mittel | Rochade-Features bei flip 2/3 nicht gespiegelt (z. B. modern) | `d70954d` |
| 6 | mittel | `validate_fen` lehnt S-Chess-Gates nach der Rochade ab (≈15 % seirawan-Daten verworfen) | `5f2921a` |
| 7 | mittel | `validate_fen` lehnt weitere gültige FENs ab (doublearmy, wolf) | `69aa842` |
| 8 | mittel | Data Race beim Start des Batch-Streams | `fdbb061`, `67fae06` |
| – | – | Overhead des NnueState-Snapshots in `do_move`: in perft ~1–6 %, in der Suche nicht messbar; kein Fix | – |

### 1. Trainer-Lib übernimmt FENs der Trainingsdaten ungeprüft (hoch)

`BatchStream::work` und `fsf_position_features` riefen `Position::set()` direkt mit der
FEN aus der Datei auf.

* Reproduktion: Crazyhouse-Datensatz mit FEN `…/RNBQKBNR[QQQ…(300)…qqq…PPP…] w KQkq - 0 1`
  → Release-Build: `*** stack smashing detected ***: terminated` (die `FeatureIndexList`
  mit 512 Einträgen läuft über); Debug: Assertion in `Zobrist::hand`.
* Die Prüfung `nw > max_active_features` lief erst *nach* dem Schreiben der Features in
  den Batch-Puffer und endete mit `abort()`.
* Stellungen mit mehr Handfiguren als Pocket-Slots (z. B. 20 Damen in Crazyhouse,
  Pocket-Tiefe 16) wurden mit kollidierenden Indizes trainiert.
* FENs anderer Varianten (Xiangqi-FEN in einer Chess-Datei) und Müll wurden als
  Trainingsstellungen übernommen.
* Ein Header mit Länge `0xFFFFFFF0` führte zu einer 4-GB-Allokation.

Fix: FEN-Validierung (`FEN::validate_fen`, s. a. #7), Vorabprüfung der Pocket-Größe,
Prüfung der Feature-Anzahl *vor* dem Schreiben, Verwerfen von Stellungen, für die die
Engine das Netz nicht verwendet (`nnue_applicable()`, z. B. Setup-Phasen), und von
Ergebnissen außerhalb von −1..1, Header-Limit 1 MiB.
Test: `tests/trainer_lib.sh` erzeugt mit `tests/trainer/mkfsf.py` 70 kaputte Dateien
(abgeschnitten, Bitflips, falsche Magic/Version, riesiger Header, falsche Variante,
Müll-FENs, übergroße Pockets) und streamt sie mit 4 Threads.

### 2. Hand-Features im inkrementellen Update ohne Pockets (niedrig)

In Drop-Varianten ohne Pocket-Features (`nnueUsePockets == false`: placement, sittuyin,
cfour, tictactoe, … – 14 Varianten) entfernte `append_changed_indices` bei jedem Drop
ein Hand-Feature, das der Refresh nie setzt (`Forward update mismatch … after P@c3` in
cfour). Die Engine nutzt das Netz in diesen Varianten nicht, solange Figuren in der Hand
sind, daher keine Auswirkung auf Bewertungen; der Selbsttest meldete aber 39 312 Fehler.
(Im alten HalfKAv2-Code steckt dasselbe Muster; er wurde wegen Bitidentität nicht
geändert und ist aus demselben Grund harmlos.)

### 3. S-Chess: abgelaufene Gates (hoch für das Training)

Die Trainingsdaten speichern FENs. Nach dem letzten Gating löscht `do_move()` die Gates
der Seite, `Position::set()` setzt bei „KQ“ aber wieder Gates auf König- und Turmfeld.
Damit sah das Netz im Training andere Eingaben als in der Engine, z. B. in
`1hbqk2r/rppp1pb1/4pn2/p3n2p/Q1P5/N2PPPPp/PP2N3/R1BEKBHR[e] b KQkcd - 1 14`.
Fix: Gates ohne Figuren zum Gaten werden in `nnue_state()` als leer kodiert (sie haben
keine Wirkung). Test: `fsf_check_incremental` vergleicht nun jede Stellung mit der
Stellung aus ihrer FEN („FEN round trip mismatch“).

### 4. loop/chessgi: Promoted-Block ohne FEN-Information (hoch für das Training)

Mit Drop-Loop-Regeln schreibt `fen()` kein `~`, die Variante hatte aber den
Promoted-Block; im Training (aus FENs) war er immer leer, in der Engine nicht.
Da Promotion bei diesen Regeln keine Rolle spielt, entfällt der Block (`!v->dropLoop`).
Gefunden durch den FEN-Roundtrip-Test (sowie den Symmetrietest).

### 5. Rochade-Features bei horizontal gespiegeltem Brett (mittel)

Bei `flip` 2 (Rotation) und 3 (Linien gespiegelt) ist das Brett der schwarzen Perspektive
horizontal gespiegelt, die Rochade-Features unterschieden aber weiter König-/Damenflügel.
In einem gespiegelten Netz (geteilte Gewichte) bedeutete dasselbe Feature für Weiß
„rechts“ und für Schwarz „links“. Betroffen bei automatischen Optionen: `modern`
(mirrored, flip 2). Außerdem akzeptierte `symmetric_rules()` flip 2/3 auch, wenn die
Rochade-Zielfelder nicht symmetrisch sind (z. B. 8×8 mit g/c).
Fix: Rechts/Links-Tausch für Schwarz bei flip 2/3, Zusatzbedingung in `symmetric_rules`.
Test: neues `fsf_check_symmetry()` vergleicht für gespiegelte Feature-Sets die Features
von Weiß in P mit denen von Schwarz in der farbvertauschten, transformierten Stellung;
ohne Fix 56 Fehler für modern, mit Fix 0 für alle Varianten.

### 6./7. Falsch abgelehnte FENs (mittel)

Die neue Validierung (#1) verwarf auf echten Generator-Daten 15,6 % der seirawan-Stellungen.
Ursache sind vorbestehende Fehler in `FEN::validate_fen` (betreffen auch pyffish/ffish.js):

* S-Chess/shouse: Gates bleiben nach der Rochade im Rochadefeld stehen („ACDad“), die
  Validierung meldet „The BLACK KING has moved“. Fix in `apiutil.h` (nur bei Gating und
  nur ohne K/Q-Flag), Testfall in `test.py`.
* doublearmy (mehrere Türme): „The BLACK ROOK on the QUEENS_SIDE has moved“;
  wolf (mehrere e.p.-Felder „b4b5“): „Invalid en-passant square“. Nicht in `apiutil.h`
  gefixt; die Trainer-Lib validiert bei Fehlern nur in Rochade/e.p. die übrigen Felder
  ohne diese, da `Position::set()` Rochaderechte und e.p.-Felder selbst prüft.

Der Selbsttest prüft jetzt auch, dass jede vom Engine geschriebene FEN diese Validierung
besteht (vorher Fehler für seirawan, shouse, doublearmy, wolf).

### 8. Data Race im Batch-Stream (mittel)

ThreadSanitizer: Worker lasen `workers.size()` (unter `mutex`), während der Konstruktor
noch `workers.emplace_back` ausführte (Reallokation, ohne Lock); die Startschleife las
`runningWorkers`, das beendete Worker dekrementieren. Fix: festes Queue-Limit und lokale
Worker-Anzahl. Mit `make trainer-lib sanitize=thread` und
`SANITIZE=-fsanitize=thread ../tests/trainer_lib.sh` jetzt ohne Befund
(vorher 2 Warnungen pro Lauf).

## Weitere Beobachtungen (nicht geändert)

* **Pocket-Tiefe** (vorbestehend, HalfKAv2-Layout, das GVN übernimmt): 2 × Linienzahl
  Slots pro Figurtyp und Farbe. Mehr Handfiguren eines Typs (theoretisch z. B. torishogi:
  16 Schwalben, 14 Slots) kollidieren mit den Slots der Gegenfarbe bzw. laufen beim
  letzten Typ in den nächsten Königsbucket oder – im letzten Bucket – hinter das Ende der
  Gewichte. Für alte Netze nicht änderbar; für GVN ggf. mit einer neuen Schema-Version.
  Die Trainer-Lib verwirft solche Stellungen jetzt.
* **Schema-Validierung** prüft nur, ob die Blöcke (Typ und Größe) eine Teilmenge der
  von der Variante unterstützten sind. Ein chess-GVN-Netz lädt daher auch in 3check,
  atomic und horde (Blöcke `pieces`+`castling` passen); ein „tagged“-Schema ohne
  Color-Block lädt ebenso. Das ist laut Design gewollt („a network may use any subset“);
  Schutz bietet wie bisher der Dateiname (Variantenpräfix).
* `GVN_BUCKET_MATERIAL` teilt durch `nnueMaxPieces`; bei einer Variante mit leerer
  Startstellung ohne Pockets wäre das 0 (kommt bei eingebauten/ini-Varianten nicht vor,
  wie beim alten Code).
* `GvnLayout::get()` ist laut Kommentar „interned“, erzeugt aber bei jedem Aufruf ein
  neues Layout (kein Fehler).
* `create_sparse_batch_stream(…, cyclic=true)` mit Daten, deren Stellungen alle verworfen
  werden, läuft endlos ohne Batches (Busy-Loop).
* `validate_fen` schreibt jede Ablehnung nach stderr – bei schlechten Daten viel Ausgabe.
* `Training::Writer` kürzt FENs > 65535 und Züge > 255 Byte stillschweigend.
* `MaxActiveFeatures` 512 reicht: das Maximum der oberen Schranke über alle Varianten
  (automatische Optionen) ist 305 (shouse). Für die alten Netze ändert sich nur die
  Kapazität der Index-Listen.
* Inkrementelle Updates: `stateBefore`/`stateAfter` werden am Anfang/Ende von `do_move`
  gesetzt, `do_move` hat keine frühen Rückgaben; Null-Züge legen keinen Akkumulator an
  und ändern keinen kodierten Zustand (Zählregel unverändert). Rückwärts-Updates nutzen
  die vertauschten Listen desselben DirtyPiece. Der Finny-Cache startet mit
  `memset` → `valid == false` → Zustandsfeatures werden gegen „leer“ gedifft. Alles durch
  die Selbsttests (vorwärts, rückwärts, Cache) über alle Varianten bestätigt.
* Laden: Größenprüfung `header + schema + fixed + dimensions × bytesPerDimension`,
  unbekannte Blocktypen werden vor dem Zugriff auf `offset[type]` abgewiesen,
  doppelte Blöcke abgelehnt, `n > 64` abgelehnt.
* Duck-Datengenerierung (depth 3, 100k Stellungen) war nach 40 min nicht fertig; der
  Generator wurde abgebrochen – die angefangene Datei diente als Test für abgeschnittene
  echte Daten (75 685 Stellungen, ohne Befund).

## Sanitizer

Builds: `make build ARCH=x86-64-avx2 largeboards=yes debug=yes sanitize="address undefined"`
und dasselbe für `trainer-lib`; zusätzlich `trainer-lib sanitize=thread`.

| Test | Ergebnis |
|---|---|
| `bench` (ASan+UBSan, Basis-Diff und final) | 0 Befunde |
| `bench <v> 16 2 9 default depth NNUE` mit 9 GVN-Netzen (chess, crazyhouse, ataxx, flipello, seirawan, 3check, xiangqi, shogi, atomic) | 0 Befunde |
| `fsf_check_incremental`, 264 Varianten × 50 Optionskombinationen (symmetry × king_buckets × flip × bucket, faktorisiert/nicht), 3 Partien × 200 Halbzüge (ASan+UBSan) | 0 Sanitizer-Befunde, 0 Indizes außerhalb des Bereichs; Fehler nur #2 |
| dto. Release, nach den Fixes, inkl. FEN-Roundtrip und -Validierung | 0 Fehler |
| `fsf_check_symmetry`, 264 Varianten, automatische Optionen und flip 0–3 | 0 Fehler (vorher: loop, chessgi, seirawan; modern ohne #5) |
| Batch-Stream auf echten Generator-Daten (chess, crazyhouse, seirawan, xiangqi, shogi, ataxx, flipello, 3check, abgeschnittene duck-Datei), 4 Threads, `GVN^` (ASan+UBSan) | 0 Befunde |
| dto. mit TSan (chess, crazyhouse, duck; `GVN^:king_buckets=1`) | vorher 2 Data-Race-Warnungen (#8), danach 0 |

## Fuzzing und Robustheit

* **Trainingsdaten:** 70 generierte Dateien (s. #1) plus eine kaputte Pocket-Datei;
  vor dem Fix Stack-Überlauf, danach keine Abstürze (ASan, Release, TSan).
* **Netze:** 91 aus einem chess-GVN-Netz erzeugte Dateien (abgeschnitten an 13 Stellen,
  angehängtes Byte, Version/Hash/Beschreibungslänge, Schema-Magic/-Version, alle
  Optionswerte inkl. ungültiger, Blockanzahl 0/1/n+1/65/2³²−1, jeder Blocktyp und
  -größe, doppelte/vertauschte Blöcke, 20 × zufällige Bitflips in den Gewichten),
  geladen mit der ASan-Engine und `go depth 5`: 63 abgelehnt (kontrollierter Abbruch
  mit Fehlermeldung, wie bei alten Netzen), 28 geladen (gültige Schemata bzw.
  Gewichts-Bitflips), **0 Abstürze**.
* **Falsche Variante:** 116 Kombinationen (9 GVN-Netze und 6 alte Netze unter dem
  Namen anderer Varianten): **0 Abstürze**; geladen wurden nur Fälle mit passenden
  Blöcken (s. o.) sowie – wie in der Basis – 3check→chess und janggi→xiangqi bei
  alten Netzen.

## Kompatibilität

Netze: alle 145 Links der Seite fairy-stockfish.github.io/nnue (Google Drive) wurden
heruntergeladen. `bench <variante> 16 1 13 default depth NNUE` mit `VariantPath=variants.ini`:

* largeboards (bmi2): 130 Netze geladen, alle Knotenzahlen identisch (Basis = Diff = final).
* ohne largeboards (bmi2): 104 Netze geladen, alle identisch.
* Nicht ladbar in Basis und neuem Stand gleichermaßen (Variante nicht definiert oder
  Definition seit dem Training geändert): alapo, antimak, backrank, coffeethreecheck,
  extinction, mak3check, makhill, makrukhouse, maktomic, massacre, shaolinking,
  stardust, twokings2, whaleshogi, xiangfu.
* ARCH: klassische `bench`-Signatur identisch für x86-64 (3576658, LB), sse41-popcnt
  (3595323, ohne LB), bmi2 (LB/ohne LB), avx2 (LB), avx512 (LB). Mit alten Netzen für
  3check, crazyhouse, xiangqi, shogi, ataxx, flipello, seirawan, janggi, capablanca,
  duck, atomic, makruk: identisch über x86-64, avx2 und avx512 (Basis und final).
* Eine Build-Option `all=yes` gibt es im Makefile nicht.

Die vollständige Tabelle steht am Ende des Berichts.

## Performance

Alle Messungen einzeln auf einem gepinnten Kern (`taskset -c 3`), bmi2-Builds. Die VM
hat ein deutliches Messrauschen (Wiederholungen derselben Konfiguration streuen um bis
zu ±10 % bei Suchläufen); Unterschiede unter ~5 % sind daher nicht signifikant.

### Overhead des NnueState-Snapshots in `do_move` (alte Netze, klassische Bewertung)

`do_move` füllt seit dem Diff zwei `NnueState`-Snapshots (je ~56 Byte) in `DirtyPiece`,
unabhängig davon, ob ein GVN-Netz geladen ist. `perft` ruft `do_move` mit `DirtyPiece`
ohne Bewertung auf und ist damit die empfindlichste Messung (Wandzeit, Läufe verschränkt):

| perft | Basis | Diff | Diff mit Snapshot nur bei GVN-Netz (Versuch) |
|---|---:|---:|---:|
| chess 6, largeboards (12 Läufe) | 3010 ms | 3060 ms (+1,7 %) | 2948 ms (−2,1 %) |
| chess 6, ohne largeboards (12 Läufe) | 2105 ms | 2122 ms (+0,8 %) | 2263 ms (+7,5 %) |
| crazyhouse 6, largeboards (5 Läufe) | 2926 ms | 2953 ms (+0,9 %) | 2729 ms (−6,7 %) |
| seirawan 5, largeboards (8 Läufe) | 763 ms | 807 ms (+5,8 %) | 790 ms (+3,5 %) |
| xiangqi 5, largeboards (5 Läufe) | 6078 ms | 6337 ms (+4,3 %) | 6047 ms (−0,5 %) |

Der Overhead des Diffs liegt in perft bei etwa 1–6 %, in der Suche ist er nicht messbar
(klassisch, 3 Mio. Knoten je Stellung, 3 Läufe, Basis → Diff: chess −1,7 %,
crazyhouse −0,3 %, xiangqi +0,6 %, seirawan +6,5 %, 3check +3,8 %; alte Netze:
3check −6,9 %, crazyhouse −9,2 %, xiangqi +0,4 %, shogi +5,5 %, ataxx +8,4 %,
flipello −6,2 %, seirawan −3,9 %, atomic +2,1 % – Vorzeichen wechseln, also Rauschen).
Eine frühere, nicht verschränkte perft-Messung hatte +7…+11 % ergeben; verschränkt
blieb davon nichts Robustes übrig.

Versuchsweise wurden die Snapshots nur aufgezeichnet, wenn ein GVN-Netz geladen ist
(globales Flag, gesetzt beim Laden). Das brachte keinen robusten Gewinn – ohne
largeboards wurde perft sogar 7 % langsamer, offenbar Code-Layout-/Inlining-Effekte –,
deshalb ist die Änderung **nicht** committet. Fazit: Overhead vernachlässigbar.

### GVN-Netze gegen alte Netze

GVN-Netze (L1 = 512, automatische Optionen, keine King-Buckets) wurden mit dem Ablauf
von `scripts/cpu_smoke_test.sh` trainiert: 100 000 Stellungen Tiefe 3, 3 Epochen
(chess, crazyhouse, ataxx, flipello, seirawan, 3check, xiangqi, shogi, atomic, modern;
für duck war die Datengenerierung zu langsam). NPS mit 3 Mio. Knoten je Stellung,
3 Läufe, finaler Stand, largeboards:

| Variante | altes Netz (Größe) | NPS alt | NPS GVN (Größe) | GVN/alt |
|---|---|---:|---:|---:|
| 3check | 47,7 MB | 865 058 | 781 751 (0,96 MB) | 0,90 |
| crazyhouse | 58,5 MB | 798 513 | 760 388 (1,30 MB) | 0,95 |
| xiangqi | 11,3 MB | 683 327 | 725 088 (1,47 MB) | 1,06 |
| shogi | 159,5 MB (Shogi-Arch.) | 798 060 | 828 197 (2,40 MB) | 1,04 |
| ataxx | 0,25 MB | 468 338 | 601 128 (0,25 MB) | 1,28 |
| flipello | 0,28 MB | 597 564 | 534 835 (0,28 MB) | 0,90 |
| seirawan | 80,2 MB | 899 966 | 775 376 (1,63 MB) | 0,86 |
| atomic | 47,7 MB | 1 183 946 | 1 029 585 (0,96 MB) | 0,87 |

GVN-Netze sind im Rahmen des Rauschens etwa gleich schnell (0,86–1,28). Die Suchbäume
unterscheiden sich (andere Bewertung), daher ist nur die Größenordnung aussagekräftig.
Ohne King-Buckets refresht GVN praktisch nur an der Wurzel: bei chess-GVN 98 Refreshes
auf 59 Mio. Akkumulator-Updates, beim alten crazyhouse-Netz (King-Buckets) 3,7 %.

### Flipello/Ataxx: Massenänderungen

`requires_refresh()` liefert für Varianten mit `flipEnclosedPieces` immer `true` (wie
bei den alten Netzen), da `DirtyPiece` die umgedrehten Steine nicht enthält. Der
Refresh läuft über den Finny-Cache, also als Differenz zum zuletzt im Thread gecachten
Zustand. Instrumentiert (`dbg_mean_of`, 1 Mio. Knoten je Stellung):

| Netz | Updates | davon Refresh | Ø geänderte Features je Update |
|---|---:|---:|---:|
| flipello GVN | 1 417 490 | 100 % | 8,2 |
| flipello alt | 1 451 642 | 100 % | 8,3 |
| ataxx GVN | 1 479 922 | 100 % | 7,0 |
| ataxx alt | 1 550 068 | 100 % | 7,3 |
| chess GVN (Vergleich, inkrementell) | 59 115 080 | 0,0002 % | 2,4 |
| crazyhouse GVN (Vergleich, inkrementell) | 1 499 900 | 0,0001 % | 3,0 |

Der Cache-Refresh ändert also nur etwa dreimal so viele Features wie ein normales
inkrementelles Update (kein Neuaufbau aus ~40–64 Features), plus einen Scan der belegten
Felder und eine Kopie des Akkumulators. Ein echter inkrementeller Pfad für Flips
(Flips in `DirtyPiece`, max. 12 Einträge) würde höchstens einen Teil davon sparen; bei
GVN und alten Netzen ist das Verhalten identisch. Kein Handlungsbedarf.

## Tests im Repository

* `tests/trainer_lib.sh` (aus `src/` nach `make trainer-lib …`): streamt kaputte
  Trainingsdaten mit 4 Threads, führt `fsf_check_incremental` (50 Optionskombinationen)
  und `fsf_check_symmetry` für 20 repräsentative Varianten aus. Mit Sanitizer-Lib:
  `SANITIZE="-fsanitize=thread" ../tests/trainer_lib.sh`.
* `tests/trainer/driver.cpp`: Testtreiber (`incr`, `sym`, `stream`), auch für alle
  Varianten nutzbar: `driver incr variants.ini 3 200 <varianten…>`.
* `tests/trainer/mkfsf.py`: erzeugt die kaputten `.fsf`-Dateien.

Nicht im Repository (Skripte im Review verwendet): Download und Vergleich der alten Netze,
Netz-Fuzzer, NPS-Messung, GVN-Training mit `scripts/cpu_smoke_test.sh`-Ablauf.

## Anhang: bench-Knotenzahlen alter Netze

Spalten: Basis `9e8f0a7` und finaler Stand `67fae06`, jeweils bmi2 mit/ohne
largeboards, `bench <variante> 16 1 13 default depth NNUE` (`FAIL`: Netz lädt nicht bzw.
Variante unbekannt). Der ursprüngliche Diff `1670389` lieferte dieselben Werte.

| Variante | Basis LB | Final LB | Basis | Final |
|---|---:|---:|---:|---:|
| 3check | 47361 | 47361 | 53514 | 53514 |
| active | 60216 | 60216 | FAIL | FAIL |
| ai-wok | 22034 | 22034 | 22402 | 22402 |
| ajax-orthodox | 66549 | 66549 | 85671 | 85671 |
| alapo | FAIL | FAIL | FAIL | FAIL |
| allwayspawns | 27799 | 27799 | 32398 | 32398 |
| almost | 34941 | 34941 | 42341 | 42341 |
| amazon | 22371 | 22371 | 43840 | 43840 |
| anti-losalamos | 108490 | 108490 | 90048 | 90048 |
| antiantichess | 80065 | 80065 | 111515 | 111515 |
| antiatomic | 59903 | 59903 | 39460 | 39460 |
| antichess | 102162 | 102162 | 174510 | 174510 |
| antihouse | 59352 | 59352 | 40939 | 40939 |
| antimak | FAIL | FAIL | FAIL | FAIL |
| asean | 31551 | 31551 | 34695 | 34695 |
| ataxx | 1282392 | 1282392 | 537204 | 537204 |
| atomar | 134627 | 134627 | 77977 | 77977 |
| atomic | 54085 | 54085 | 34301 | 34301 |
| atomic-giveaway | 88662 | 88662 | 140261 | 140261 |
| atomicduck | 1327990 | 1327990 | 807098 | 807098 |
| backrank | FAIL | FAIL | FAIL | FAIL |
| berolina | 25017 | 25017 | 36029 | 36029 |
| blackletter | 35199 | 35199 | FAIL | FAIL |
| breakthrough | 24358 | 24358 | 24358 | 24358 |
| breakthrough6 | 120145 | 120145 | 96867 | 96867 |
| breakthrough7 | 58471 | 58471 | 60722 | 60722 |
| buffalo | 29080 | 29080 | FAIL | FAIL |
| bughouse | 54920 | 54920 | 59340 | 59340 |
| cannonshogi | 53827 | 53827 | FAIL | FAIL |
| capablanca | 44937 | 44937 | FAIL | FAIL |
| capahouse | 46718 | 46718 | FAIL | FAIL |
| capture | 120370 | 120370 | 69136 | 69136 |
| captureall | 29573 | 29573 | 19266 | 19266 |
| capturethequeen | 842534 | 842534 | 2215948 | 2215948 |
| castle | 246721 | 246721 | 202926 | 202926 |
| caught-in-a-snag | 13623 | 13623 | 26910 | 26910 |
| chak | 62145 | 62145 | FAIL | FAIL |
| chaturanga | 27456 | 27456 | 22128 | 22128 |
| checkmateless | 39962 | 39962 | 30267 | 30267 |
| checkshogi | 18691 | 18691 | FAIL | FAIL |
| chennis | 16716 | 16716 | 32317 | 32317 |
| chessvshp | 31390 | 31390 | 51051 | 51051 |
| chigorin | 12784 | 12784 | 18654 | 18654 |
| clobber | 372811 | 372811 | 262084 | 262084 |
| clobber10 | 151008 | 151008 | FAIL | FAIL |
| codrus | 110255 | 110255 | 68058 | 68058 |
| coffeehouse | 54306 | 54306 | 131120 | 131120 |
| coffeethreecheck | FAIL | FAIL | FAIL | FAIL |
| coregal | 79438 | 79438 | 59040 | 59040 |
| courier | 47002 | 47002 | FAIL | FAIL |
| crazyhouse | 17679 | 17679 | 25307 | 25307 |
| crossderby | 30423 | 30423 | 31396 | 31396 |
| crossing | 19957 | 19957 | 31811 | 31811 |
| crusade | 0 | 0 | 0 | 0 |
| dobutsu | 8403 | 8403 | 8403 | 8403 |
| doublearmy | 27422 | 27422 | 34354 | 34354 |
| dragon | 26242 | 26242 | 22543 | 22543 |
| dragon-chess | 35465 | 35465 | 101663 | 101663 |
| dragonfly | 30944 | 30944 | 27284 | 27284 |
| duck | 1052455 | 1052455 | 808495 | 808495 |
| elimination | 97067 | 97067 | 98024 | 98024 |
| empire | 83574 | 83574 | 261479 | 261479 |
| euroshogi | 23407 | 23407 | 19266 | 19266 |
| extinction | FAIL | FAIL | FAIL | FAIL |
| flipello | 19164 | 19164 | 35031 | 35031 |
| forward | 105985 | 105985 | 52587 | 52587 |
| gethenian | 25001 | 25001 | 23762 | 23762 |
| gorogoroplus | 12025 | 12025 | 11847 | 11847 |
| grand | 53945 | 53945 | FAIL | FAIL |
| grandhouse | 39198 | 39198 | FAIL | FAIL |
| grasshopper | 28444 | 28444 | 27342 | 27342 |
| gustav3 | 34465 | 34465 | FAIL | FAIL |
| hoppelpoppel | 67074 | 67074 | 31613 | 31613 |
| horde | 29126 | 29126 | 16519 | 16519 |
| isolation | 4052934 | 4052934 | 3609454 | 3609454 |
| janggi | 25292 | 25292 | FAIL | FAIL |
| jesonmor | 98791 | 98791 | FAIL | FAIL |
| judkins | 26339 | 26339 | 14546 | 14546 |
| kamikazerooks | 40004 | 40004 | 41958 | 41958 |
| karouk | 38756 | 38756 | 99638 | 99638 |
| khans | 42620 | 42620 | 33969 | 33969 |
| kinglet | 25696 | 25696 | 38376 | 38376 |
| kingofthehill | 19276 | 19276 | 17650 | 17650 |
| knightmate | 28553 | 28553 | 28577 | 28577 |
| kyotoshogi | 23968 | 23968 | 25040 | 25040 |
| la-mancha-squeez | 42610 | 42610 | FAIL | FAIL |
| legan | 23086 | 23086 | 28844 | 28844 |
| losalamos | 37593 | 37593 | 38820 | 38820 |
| losers | 199565 | 199565 | 217354 | 217354 |
| mak3check | FAIL | FAIL | FAIL | FAIL |
| makhill | FAIL | FAIL | FAIL | FAIL |
| makpong | 32722 | 32722 | 32249 | 32249 |
| makruk | 38846 | 38846 | 36282 | 36282 |
| makrukhouse | FAIL | FAIL | FAIL | FAIL |
| maktomic | FAIL | FAIL | FAIL | FAIL |
| manchu | 31289 | 31289 | FAIL | FAIL |
| mansindam | 18494 | 18494 | FAIL | FAIL |
| massacre | FAIL | FAIL | FAIL | FAIL |
| minihouse | 42338 | 42338 | 38113 | 38113 |
| minishogi | 16159 | 16159 | 16159 | 16159 |
| minixiangqi | 31217 | 31217 | 14979 | 14979 |
| misere | 57292 | 57292 | 35790 | 35790 |
| mounted | 78271 | 78271 | 53753 | 53753 |
| newzealand | 39354 | 39354 | 55181 | 55181 |
| nightrider | 75564 | 75564 | 72501 | 72501 |
| nuclear | 119768 | 119768 | 79071 | 79071 |
| omicron | 56043 | 56043 | FAIL | FAIL |
| orda | 31055 | 31055 | 71911 | 71911 |
| ordamirror | 29372 | 29372 | 28276 | 28276 |
| pawnback | 20430 | 20430 | 26038 | 26038 |
| pawnsideways | 42141 | 42141 | 55501 | 55501 |
| pawnsking | 73052 | 73052 | 69718 | 69718 |
| perfect | 52785 | 52785 | 80551 | 80551 |
| petrified | 62352 | 62352 | 121242 | 121242 |
| racingchess | 39616 | 39616 | 25695 | 25695 |
| racingkings | 129077 | 129077 | 129035 | 129035 |
| rookmate | 20819 | 20819 | 36826 | 36826 |
| seirawan | 29918 | 29918 | 49841 | 49841 |
| shako | 104112 | 104112 | FAIL | FAIL |
| shaolinking | FAIL | FAIL | FAIL | FAIL |
| shatar | 27997 | 27997 | 25526 | 25526 |
| shatranj | 31528 | 31528 | 33779 | 33779 |
| shinobi | 70954 | 70954 | 43875 | 43875 |
| shinobiplus | 725271 | 725271 | 1931239 | 1931239 |
| shogi | 17383 | 17383 | FAIL | FAIL |
| shogun | 16457 | 16457 | 28692 | 28692 |
| shoshogi | 29571 | 29571 | FAIL | FAIL |
| shouse | 43705 | 43705 | 63301 | 63301 |
| sittuyin | 101772 | 101772 | 75650 | 75650 |
| sixthrank | 59504 | 59504 | 40759 | 40759 |
| snailtrail | 7654 | 7654 | 4179 | 4179 |
| spartan | 26387 | 26387 | 28034 | 28034 |
| squatter | 25416 | 25416 | 26319 | 26319 |
| stardust | FAIL | FAIL | FAIL | FAIL |
| synochess | 19727 | 19727 | 36793 | 36793 |
| threekings | 45110 | 45110 | 30122 | 30122 |
| torishogi | 13606 | 13606 | 13486 | 13486 |
| torpedo | 26596 | 26596 | 22998 | 22998 |
| troitzky | 43417 | 43417 | FAIL | FAIL |
| twokings2 | FAIL | FAIL | FAIL | FAIL |
| whaleshogi | FAIL | FAIL | FAIL | FAIL |
| wolf | 104141 | 104141 | FAIL | FAIL |
| xiangfu | FAIL | FAIL | FAIL | FAIL |
| xiangqi | 31890 | 31890 | FAIL | FAIL |
| xiangqihouse | 68572 | 68572 | FAIL | FAIL |
