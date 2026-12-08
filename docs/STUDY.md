# BoingTooth — studio di fattibilità

Data: 2026-12-08. Stato: studio, nessun codice ancora. Le note di ricerca complete, con le fonti,
sono in [research/](research/): [hardware.md](research/hardware.md) (chip Bluetooth del Pi),
[emu68.md](research/emu68.md) (accesso alle periferiche da 68k sotto Emu68),
[host-stack.md](research/host-stack.md) (stack Bluetooth e integrazione AmigaOS).
Ciò che lì è marcato UNVERIFIED va verificato prima di scriverci codice sopra.

## 1. Obiettivo

Bluetooth su Amiga classico con PiStorm + Emu68, usando il controller Bluetooth già presente sul
Raspberry Pi (BCM43xx). Primo traguardo: tastiere e mouse Bluetooth che funzionano come quelli
nativi. Poi gamepad, seriale Bluetooth e dispositivi BLE.

Progetto a sé: non dipende da aga-storm né da RGB2RTG e non ne usa il codice.

## 2. Conformità alle regole di Emu68

Riferimento: `AGENTS.md` del repository Emu68.

| Regola | Come BoingTooth la rispetta |
|---|---|
| 1. Instruction set definitivo, nessun canale di controllo | Nessuna istruzione nuova, nessun `MOVEC`, nessun indirizzo magico. Solo codice 68k normale. |
| 2. Niente codice nativo | Nessuna riga di codice ARM. Tutto gira come 68k. |
| 3. Niente emulazione hardware | Non emula nulla dell'Amiga: aggiunge una periferica reale del Pi. |
| 4. Niente dispositivi virtuali lato ARM | Il chip Bluetooth è hardware reale; Emu68 non deve implementare niente. |
| 5. Driver in puro 68k | È esattamente questo: un driver AmigaOS che parla con PL011, GPIO e mailbox. |
| 6–7. EL2 e core riservati | Non tocca né EL2 né l'assegnazione dei core. |

Il driver si installa da disco (`DEVS:`), non dentro la ROM di Emu68: inserirlo in `src/boards/`
toccherebbe il percorso di avvio, che è tra le cose da chiedere prima al maintainer.

Oltre ai registri di UART, GPIO e DMA, BoingTooth usa solo componenti già esistenti in Emu68-tools:
`mailbox.resource` (accensione del chip e clock, l'uso previsto dalla regola 2), `devicetree.resource`
e, su Pi 4, `gic400.library` per gli interrupt.

## 3. Hardware

### 3.1 Schede e chip

| Scheda | Chip BT | Firmware (.hcd) | Note |
|---|---|---|---|
| Pi Zero 2 W | BCM43430B0 | `BCM43430B0.hcd` | verificato |
| Pi 3B | famiglia BCM43430 | probabilmente `BCM43430A1.hcd` | da verificare |
| Pi 3A+ | CYW43455 (= BCM4345C0) | `BCM4345C0.hcd` | dal device tree mainline; **scheda di prova** |
| Pi 3B+ | BCM4345C0 | `BCM4345C0.hcd` | verificato |
| Pi 4B | BCM4345C0 | `BCM4345C0.hcd` | molto probabile |
| CM4 wireless | come Pi 4 | come Pi 4 | i CM4 senza wireless non hanno BT |

Il firmware si sceglie a runtime: dopo `HCI_Reset` si legge `HCI_Read_Local_Version` e il campo
LMP subversion identifica il chip (0x2209 = 43430A1, 0x410C = 43430B0, 0x6119 = 4345C0).

**Licenza del firmware:** è un blob Cypress/Infineon con una sua EULA. Finché non l'abbiamo letta,
BoingTooth non lo ridistribuisce: l'utente lo copia in `DEVS:Firmware/BoingTooth/` dal pacchetto
`bluez-firmware` di Raspberry Pi OS (stesso modello già usato per il firmware Wi-Fi di WiFiPi).

### 3.2 Collegamenti

- **UART:** il chip è collegato ai GPIO 30–33, interni alla scheda e non sul connettore del PiStorm.
  - GPIO 30 = CTS, 31 = RTS, 32 = TXD, 33 = RXD, funzione ALT3 → **PL011 UART0** (0xF2201000 nella mappa di Emu68).
  - In alternativa la mini-UART su ALT5, che però ha un FIFO di soli 8 byte.
- **Libertà della UART:** nelle build PiStorm Emu68 non scrive mai su PL011, su GPFSEL3, sui GPIO
  30–33 né sulla mini-UART. Il log di debug esce in bit-bang su GPIO 5/27. La UART0 è quindi libera.
- **Accensione (BT_REG_ON):** su 3B+, 4B e CM4 è il pin 0 dell'espansore GPIO del firmware VideoCore,
  pilotato via mailbox: `MB_SetGPIOState(128 + 0, 1)`. Il pin 1 è WL_ON (Wi-Fi): non va toccato.
  Su Zero 2 W e 3B il meccanismo è da verificare.
  **Pi 3A+:** il device tree mainline (`bcm2837-rpi-3-a-plus.dts`) dice che BT_REG_ON e WL_REG_ON
  sono collegati **a un'unica linea** dell'espansore, chiamata `BT_WL_ON` (pin 1). Il device tree
  di Raspberry Pi per la 3B+ invece li separa (pin 0 = BT_ON, pin 1 = WL_ON). Quindi:
  - il pin non va scritto fisso nel codice: si legge `shutdown-gpios` del nodo `bluetooth` dal
    device tree passato dal firmware (`devicetree.resource`); se manca, si usa una tabella per modello;
  - dove la linea è condivisa, BoingTooth non deve mai spegnerla: se è già alta (perché
    `WiFiPi.device` ha acceso il Wi-Fi), non la tocca; spegnerla resetterebbe anche il Wi-Fi.
- **Clock LPO a 32,768 kHz:** secondo i device tree arriva da GPIO 43 in funzione GPCLK2. Da
  verificare se il firmware lo configura già all'avvio o se dobbiamo farlo noi.
- **Clock della UART:** si legge con `MB_GetClockRate(2)`. A 3 MHz di base non si arriva a 3 Mbaud;
  per HID bastano 115200–921600 baud.

### 3.3 Sequenza di inizializzazione (da `btbcm.c` / `hci_bcm.c` di Linux)

1. GPFSEL3: GPIO 30–33 in ALT3. Pull-up/down con `GPIO_PUP_PDN_CNTRL_REG` su Pi 4, `GPPUD` su Pi 3.
2. PL011: disabilita, 115200 8N1, FIFO e RTS/CTS hardware attivi, abilita.
3. BT_ON alto via mailbox, attesa 100–120 ms.
4. `HCI_Reset`, attesa 100 ms; `HCI_Read_Local_Version` per scegliere il file `.hcd`.
5. `0xFC2E` Download_Minidriver, attesa 50 ms; invio di tutti i comandi contenuti nel `.hcd`; attesa 250 ms.
6. Di nuovo `HCI_Reset` e `HCI_Read_Local_Version` (ora con il firmware caricato).
7. Opzionale: `0xFC18` per alzare il baud rate, poi stesso baud sul PL011.
8. Indirizzo BD_ADDR: se il chip restituisce un indirizzo non valido (es. `AA:AA:AA:AA:AA:AA`),
   ne impostiamo uno con `0xFC01`, derivato dal MAC della scheda (tag mailbox `0x00010003`).

### 3.4 Interrupt o polling

- **Pi 4 / CM4:** la `gic400.library` di Emu68-tools permette di agganciare un interrupt del GIC a
  un server Exec (`AddIntServerEx`, come fa `VideoCore.card` per il VBlank). L'IRQ della UART0 si
  legge dal device tree.
- **Pi 3 / Zero 2 W:** nessun percorso di interrupt verso il 68k. Si fa polling, come fanno già
  `brcm-sdhc.device` e `WiFiPi.device`.
- Con RTS/CTS hardware il polling non perde dati: se non leggiamo, il chip si ferma. Il FIFO del
  PL011 è di 32 byte; un task che legge ogni 1–2 ms basta ampiamente per l'HID.

Piano: si parte con il polling su tutte le schede. L'interrupt su Pi 4 viene dopo, come ottimizzazione.

## 4. Stack Bluetooth

**Non esiste uno stack Bluetooth per AmigaOS 3.x.** AmigaOS 4 non ne ha uno funzionante e Poseidon
non ha una classe Bluetooth. Le alternative portabili non vanno bene:

| Stack | Problema |
|---|---|
| BTstack | licenza non commerciale, incompatibile con la GPL |
| NimBLE | solo BLE; Apache-2.0, incompatibile con GPL-2.0-only |
| Zephyr | Classic sperimentale, dipende dal kernel Zephyr; Apache-2.0 |
| BlueZ | GPL, ma legato a Linux e troppo grande |

**Decisione proposta:** stack minimo scritto da zero in C 68k (GCC di Bebbo, come Emu68-tools),
licenza GPL-2.0-or-later. Si usano le specifiche Bluetooth come riferimento e BlueZ solo da leggere.

Strati, in ordine:

1. **H4** (pacchetti HCI su UART) + gestione comandi/eventi.
2. **GAP:** inquiry, nome remoto, connessione ACL.
3. **L2CAP** in modalità base (canali e segnalazione).
4. **SDP** client (per leggere il record HID del dispositivo).
5. **HIDP host:** canali di controllo (PSM 0x11) e interrupt (PSM 0x13). Si parte dal "boot protocol"
   di tastiera e mouse, che non richiede di interpretare il report descriptor.
6. **Pairing:** Secure Simple Pairing (Just Works e Passkey). I calcoli ECDH P-256 li fa il chip;
   l'host conserva solo la link key. PIN legacy per i dispositivi vecchi.
7. Fasi successive: parser dei report descriptor (gamepad), BLE (ATT/GATT/SMP, HID over GATT), RFCOMM/SPP.

## 5. Integrazione con AmigaOS

- **`boingtooth.device`:** possiede la UART e il chip, contiene lo stack e ha un task proprio.
- **Tastiera e mouse:** eventi `IECLASS_RAWKEY` / `IECLASS_RAWMOUSE` inviati a `input.device` con
  `IND_WRITEEVENT`, da un task (non da interrupt). Serve una tabella da usage HID a raw key Amiga,
  da scrivere a mano.
- **Gamepad:** `lowlevel.library` `ReadJoyPort` va patchata (come fanno Poseidon e ANAIIS). La patch
  è opzionale e non deve rompere le porte joystick native.
- **Seriale (fase successiva):** `btserial.device` compatibile con `serial.device`, sopra RFCOMM.
- **Preferenze:** un programma per cercare, abbinare e dimenticare i dispositivi. Le link key vanno
  in `ENVARC:BoingTooth/`.

## 5bis. Audio

### Cosa si può fare e cosa no

| Caso | Fattibile? | Perché |
|---|---|---|
| Audio di Paula (giochi, demo, tracker che scrivono sui registri) verso cuffie BT | **No** | Bisognerebbe catturare l'uscita di Paula: è emulazione hardware, esclusa dalla regola 3 ("audio from the Amiga over HDMI" è citato come conseguenza accettata). |
| Programmi che suonano tramite **AHI** verso cuffie/casse BT | **Sì** | Un driver AHI `boingtooth.audio` è una scheda audio come le altre: codice 68k che parla con hardware reale (il chip BT). Non emula niente. |
| Telefono → Amiga (l'Amiga fa da cassa BT, A2DP sink) | Sì, ma di nicchia | Si decodifica SBC sul 68k e si suona su Paula tramite AHI. |
| Microfono / cuffie con microfono (HFP, SCO) | Dopo | Qualità bassa (8–16 kHz), utilità limitata su Amiga. |

Il caso utile è il secondo: lettori MP3/MOD che usano AHI (HippoPlayer, AmigaAMP, Eagleplayer con
uscita AHI, Workbench) e giochi che hanno l'opzione AHI.

### Cosa serve

- **Protocolli:** AVDTP (apertura dello stream e negoziazione del codec) e A2DP sopra L2CAP; AVRCP
  per i tasti play/pausa/volume delle cuffie (opzionale). SDP per trovare il servizio.
- **Codec:** SBC, obbligatorio per A2DP e l'unico necessario. L'encoder si scrive in C 68k; il costo
  in CPU su Emu68 è da misurare, ma SBC è stato progettato per CPU molto più lente.
- **Driver AHI:** `boingtooth.audio` in `DEVS:AHI/`, con modalità a 44,1 e 48 kHz stereo.

### Il problema vero: la banda sulla UART

- SBC ad alta qualità: circa 330 kbit/s, cioè ~45 KB/s con l'overhead L2CAP/ACL.
- A 921600 baud la UART porta ~92 KB/s: ci sta, ma al 50% del carico. Meglio 2–3 Mbaud (richiede
  di alzare il clock della UART via mailbox, da verificare).
- Il FIFO del PL011 è di 32 byte: a 921600 baud si svuota in ~0,35 ms. Riempirlo leggendo a
  intervalli, come basta per l'HID, qui consumerebbe molta CPU. Opzioni:
  1. **Pi 4 / CM4:** interrupt di FIFO in trasmissione tramite `gic400.library`.
  2. **DMA del Pi:** il controller DMA del SoC può alimentare la UART da solo. È hardware reale
     programmato dal 68k, quindi ammesso dalla regola 5. C'è su tutti i modelli, 3A+ compresa
     (BCM2837, stesso controller del BCM2835):
     - 16 canali a 0x7E007000 (CPU: base periferiche + 0x7000); 0–6 completi, 7–14 "lite" (bastano per la UART);
     - richieste DMA del PL011: **DREQ 12 = TX**, **DREQ 14 = RX**; si abilitano nel registro `DMACR` del PL011;
     - canali lasciati liberi dal firmware: maschera `brcm,dma-channel-mask = 0x7f35` nel device tree
       (canali 0, 2, 4, 5, 8–14); si legge a runtime dal nodo `dma`;
     - Emu68 non usa il DMA (nessun riferimento nel sorgente); `sdhost` in Linux usa DREQ 13, che a noi non serve;
     - indirizzi: il DMA vede indirizzi di bus. Precedente in Emu68-tools: `unicam.resource` passa al
       VideoCore `0xC0000000 | indirizzo` dei buffer 68k. I buffer vanno scaricati dalla cache prima
       del trasferimento (`CachePreDMA`, come fa `mailbox.resource`);
     - rischio: Linux su Pi non usa il DMA per la UART0 (nessun `dmas` sul nodo), quindi è un percorso
       poco collaudato. È la prova 3 del collaudo (F5); il driver ha comunque il ripiego in polling.
  3. **Ripiego se il DMA non funziona con la UART:** su Pi 3 / Zero 2 W (senza interrupt) solo
     bitrate SBC ridotti o un task dedicato ad alta priorità.
- Wi-Fi e Bluetooth sono lo stesso chip: con `WiFiPi.device` attivo lo streaming può avere
  interruzioni. Da provare.

### Limiti da dichiarare agli utenti

- Solo programmi che usano AHI. Niente audio di Paula, quindi niente demo e la maggior parte dei giochi.
- Latenza tipica di A2DP: 150–250 ms. Va bene per la musica, non per giocare.

## 6. Metodo di sviluppo e fasi

### Regola

BoingTooth **non** cresce per funzionalità aggiunte una alla volta. Si progetta tutto prima e ogni
file, quando viene scritto, è già nella sua versione finale con tutte le funzionalità previste
(HID, gamepad, BLE, seriale, audio, pairing, DMA, interrupt...). Un file già scritto si modifica
solo per correggere errori emersi dai test, mai per aggiungere funzionalità di una fase successiva.

Conseguenze:

- Tutte le decisioni aperte vanno chiuse **prima** di scrivere il primo file di codice.
- Le incognite hardware (pin di accensione, clock LPO, DMA sulla UART, interrupt) non si risolvono
  aspettando la prova: il codice le gestisce tutte fin dall'inizio (legge il device tree, prova il
  DMA e se non va usa il polling, usa gli interrupt solo se `gic400.library` c'è). La prova dice
  quale ramo viene usato, non costringe a riscrivere.
- Le interfacce tra i moduli (header, strutture, comandi del device) si scrivono per prime e
  complete: sono il contratto che permette di scrivere ogni file una volta sola.
- Niente stub, niente "TODO: fase successiva", niente file provvisori.

### Fasi

| # | Fase | Prodotto | Finita quando |
|---|---|---|---|
| F1 | Decisioni | sezione "Decisioni" in questo studio | tutti i punti aperti hanno una risposta |
| F2 | Progetto completo | `docs/DESIGN.md`: architettura, elenco di **tutti** i file con compito e dipendenze, API del device, formati dei dati, gestione errori | ogni file da scrivere è descritto e nessuna funzione resta senza file |
| F3 | Interfacce | tutti gli header (`include/`), definitivi | compilano insieme senza errori |
| F4 | Implementazione | tutti i file `.c`, scritti in ordine di dipendenza, ciascuno completo | tutto compila; i test su PC dello stack passano |
| F5 | Collaudo su Pi 3A+ | correzioni ai soli errori trovati | lista di prove qui sotto superata |
| F6 | Rilascio | installer, README con modelli testati e non testati | pacchetto pronto |

Prove di F5 (sono verifiche, non fasi di sviluppo; l'ordine segue le dipendenze):

1. Accensione del chip e risposta a `HCI_Reset`.
2. Caricamento del firmware e versione corretta.
3. DMA sulla UART: funziona o si usa il polling.
4. Ricerca dei dispositivi.
5. Tastiera e mouse Bluetooth classici, pairing e riconnessione dopo il riavvio.
6. Gamepad.
7. Dispositivi BLE.
8. Seriale Bluetooth.
9. Audio su cuffie Bluetooth tramite AHI.
10. Tutto insieme, anche con `WiFiPi.device` attivo.

Le prove 1–3 sono quelle a rischio: se una fallisce per un limite dell'hardware e non per un errore
del codice, il progetto va rivisto prima di proseguire.

## 6bis. Compatibilità con tutti i modelli e banco di prova

Obiettivo: un solo `boingtooth.device` che funziona su tutti i Pi con Bluetooth usati con PiStorm
(Zero 2 W, 3B, 3A+, 3B+, 4B, CM4 wireless). Unica scheda di prova disponibile: **Pi 3A+**.

Regole di progetto per non legarsi alla 3A+:

1. **Niente scritto fisso:** base delle periferiche, nodo UART, pin di accensione e numero di
   interrupt si leggono dal device tree. Valori di riserva in una tabella per modello, isolata in un file.
2. **Il chip si riconosce da sé:** dopo il reset si legge `HCI_Read_Local_Version` e si sceglie il
   `.hcd`. Mai dedurre il chip dal modello di Pi.
3. **Polling come percorso base:** la 3A+ (BCM2837) non ha il GIC, quindi tutto deve funzionare senza
   interrupt. Gli interrupt di Pi 4 sono un'aggiunta facoltativa, attivata solo se `gic400.library` c'è.
4. **Differenze Pi 3 / Pi 4 in un solo punto:** pull dei GPIO (`GPPUD` contro
   `GPIO_PUP_PDN_CNTRL_REGn`) e clock della UART, dietro due funzioni.
5. **Log diagnostico:** un comando `BoingTooth INFO` stampa modello, chip, versione del firmware,
   pin usati e baud. Serve a chi prova su altri modelli per mandare segnalazioni utili.

Cosa significa provare solo sulla 3A+:

| Modello | Stato atteso |
|---|---|
| Pi 3A+ | provato da noi |
| Pi 3B+ | stesso chip e stesso SoC: rischio basso (cambia solo il pin di accensione) |
| Pi 3B, Zero 2 W | chip diverso (famiglia 43430): rischio medio, servono tester |
| Pi 4B, CM4 | SoC diverso (BCM2711): rischio medio, servono tester |

I modelli non provati vanno dichiarati "non testati" nel README finché qualcuno non li conferma.

Per l'audio la 3A+ è il caso peggiore: niente interrupt, quindi il DMA del Pi diventa
probabilmente necessario. Se funziona lì, funziona ovunque.

## 7. Da verificare sull'hardware (prove di F5; il codice gestisce già tutti i casi)

1. Il tag mailbox `0x00038041` con il pin 128 accende davvero il Bluetooth? La wiki del firmware lo
   descrive come "LED di bordo"; il driver Linux `gpio-raspberrypi-exp` lo usa per l'espansore.
2. Il clock LPO su GPIO 43 / GPCLK2 è già attivo dopo l'avvio del firmware?
3. Il PiStorm usa in qualche modo i GPIO 30–33? (Sono interni alla scheda, quindi non dovrebbe; manca lo schema.)
4. L'accesso ai registri delle periferiche dalla mappatura cached di Emu68 è affidabile per la UART?
   (Funziona per SDHC e Wi-Fi; per sicurezza: polling dei flag di stato e niente accessi combinati.)
5. Sulla 3A+: quale pin dell'espansore accende il chip con il device tree che il firmware passa
   davvero a Emu68 (0 o 1), e se è condiviso con il Wi-Fi. Su Zero 2 W e 3B: come si accende e quale `.hcd` usa.
6. Coesistenza con `WiFiPi.device` (stesso chip combo; alimentazione separata o condivisa a seconda
   del modello, vedi 3.2): Wi-Fi e BT insieme, e cosa succede se `WiFiPi.device` riaccende il chip.
7. Testo della EULA del firmware Cypress.

## 8. Avvertenze per l'eventuale contributo a Emu68-tools

`i2c.library/include/common/bcm_gpio.h` definisce `GPIO_AF_3 = 0b110`, uguale ad ALT2: per ALT3 il
valore corretto è `0b111`. Non va riusato per la UART. Su Pi 4 le resistenze di pull si impostano con
`GPIO_PUP_PDN_CNTRL_REGn`, non con `GPPUD`.
