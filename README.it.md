# Force Commander Revived

*[Read in English](README.md)*

[![Support me on Ko-fi](https://ko-fi.com/img/githubbutton_sm.svg)](https://ko-fi.com/xsauroxplayer)

![Una schermaglia su Tatooine in 21:9](docs/screenshot.png)

**Star Wars: Force Commander** (LucasArts / Ronin Entertainment, 2000), lo strategico in tempo reale in 3D, in
italiano e in inglese, su Windows 10 e 11. Il gioco era fatto per Windows 95/98 con Direct3D 7 e due CD. Questo
progetto gli dà una nuova `dinput.dll`, messa accanto al `Focom.exe` invariato dell'aggiornamento ufficiale 1.1: disegna
il gioco con Direct3D 9 alla risoluzione del monitor, corregge i bug che lo bloccano sui PC di oggi e lo fa partire
dalla sua cartella senza i dischi.

## Giocare

1. Scarica `ForceCommander-Revived.zip` dalla pagina [Releases](../../releases) ed estrailo.
2. Avvia `ForceCommander\ForceCommander.exe` e scegli la lingua: Italiano o English. Spunta "Ricorda la scelta" per
   non vedere più la finestra; `ForceCommander.exe --ask` la fa tornare.

Non serve installare niente, montare immagini o avere i CD, e niente viene scritto nel registro o fuori dalla cartella
del gioco. Prima parte l'introduzione (Esc la salta), poi il gioco va in una finestra senza bordi a schermo intero, alla
risoluzione del monitor. Su un monitor largo il campo di battaglia riempie tutto lo schermo; menu e HUD restano 4:3 al
centro.

Tasti della telecamera predefiniti (si cambiano nelle opzioni del gioco):

| Tasto | Azione |
| --- | --- |
| W / S | telecamera avanti / indietro |
| A / D | telecamera a sinistra / destra |
| Q / E | ruota la telecamera |
| Z / C | telecamera su / giù |
| G / B | zoom avanti / indietro |
| mouse ai bordi dello schermo | scorre la visuale |

## Cosa corregge

- **Schermo nero all'avvio.** Il gioco confronta la memoria video libera come numero con segno: con 2 GB o più liberi
  non trovava nessuna modalità video valida e non apriva mai lo schermo. La memoria che gli viene indicata è limitata a
  1 GB.
- **Grafica.** Il Direct3D 7 viene disegnato con Direct3D 9 alla grandezza del monitor (il Direct3D 7 di Windows si
  ferma a 2048 pixel), in una finestra senza bordi a schermo intero o in finestra.
- **Widescreen** (`widescreen=1`, attivo di serie). Il campo di battaglia riempie uno schermo 16:9 o 21:9 con una
  visuale più ampia invece di un'immagine stirata; il terreno ai lati non viene più scartato come se la visuale fosse
  4:3, il cursore arriva ai lati dello schermo e lì la visuale scorre. Menu, HUD e filmati restano 4:3. Con
  `widescreen=0` il gioco viene mostrato 4:3 al centro dello schermo.
- **I CD.** Entrambi i dischi e l'aggiornamento 1.1 sono in un'unica cartella: ai controlli del disco si risponde senza
  disco e il gioco non chiede più il disco 2.
- **Filmati.** Il gioco andava in crash all'avvio del primo filmato su schermi larghi più di circa 2000 pixel (traboccava
  un buffer di riga sullo stack).
- **Musica.** Sui processori multi-core la musica poteva fermarsi e ripetere all'infinito l'ultimo secondo (due thread
  aggiornavano lo stesso contatore senza sincronizzazione).
- **Due lingue.** Il testo italiano viene mostrato quando lo si sceglie nel launcher, con i tasti corrispondenti.
- **Impostazioni.** Il gioco scriveva le impostazioni in `HKEY_LOCAL_MACHINE`, che su Windows 10/11 richiede i diritti
  di amministratore: ora stanno in `ForceCommander.ini`.
- **Selezione delle unità.** Il gioco trova cosa c'è sotto il cursore con una funzione di Direct3D 7 (le estensioni
  del clip status) che il nuovo renderer fornisce.

Il multiplayer (DirectPlay) non è stato provato.

## Impostazioni

`ForceCommander.ini`, accanto a `ForceCommander.exe`:

| Sezione | Chiave | Valori (predefinito per primo) | Effetto |
| --- | --- | --- | --- |
| `[port]` | `language` | `en`, `it` | la lingua dei testi del gioco (la scrive il launcher) |
| `[port]` | `log` | `1`, `0`, `2` | `ForceCommander.log`: 0 niente, 1 problemi, 2 di più |
| `[launcher]` | `language` | `ask`, `en`, `it` | chiedere la lingua a ogni avvio, o avviare sempre questa |
| `[display]` | `mode` | `borderless`, `window`, `fullscreen` | borderless copre il monitor |
| `[display]` | `width`, `height` | `0`, *pixel* | la grandezza del gioco: 0 = il monitor (in finestra: 3/4) |
| `[display]` | `widescreen` | `1`, `0` | il campo di battaglia riempie uno schermo più largo del 4:3 con una visuale più ampia |
| `[display]` | `renderer` | `d3d9`, `system` | il renderer Direct3D 9 del port, o il Direct3D 7 di Windows (al massimo 2048 pixel) |
| `[display]` | `vsync` | `1`, `0` | aspetta l'aggiornamento del monitor |

Le impostazioni del gioco stesso sono nelle sezioni `[reg:...]` dello stesso file; i giocatori e le loro partite
salvate sono in `Resource\Players`.

## Compilare

Servono Python 3, 7-Zip e Visual Studio 2022 con C++. Le immagini dei dischi e l'aggiornamento non sono in questo
repository: metti `Star Wars Force Commander CD1.iso` e `CD2.iso` nella cartella del repository e l'aggiornamento
ufficiale `FocomUpdate1_1.exe` in `downloads\patch11\`, oppure passa i loro percorsi.

```
powershell -ExecutionPolicy Bypass -File tools/make_dist.ps1 [-Cd1 "CD1.iso"] [-Cd2 "CD2.iso"] [-Patch "FocomUpdate1_1.exe"]
```

Esegue `build.bat` (la DLL e il launcher) e `tools\build.py` (la cartella del gioco, letta direttamente dalle immagini
dei dischi; l'aggiornamento viene spacchettato senza eseguirlo), poi scrive `dist\ForceCommander\` e
`dist\ForceCommander-Revived.zip`. Per lo sviluppo, `python tools\build.py` e `build.bat` creano il gioco in `game\`.

Il contenuto delle cartelle e le variabili d'ambiente per i test sono descritti nel [README in inglese](README.md).

## Licenza

Il codice di questo repository è sotto [licenza MIT](LICENSE). Star Wars: Force Commander e i suoi dati appartengono
ai rispettivi titolari dei diritti.

## Supporto

Questo progetto è gratuito. Se ti è utile, puoi [offrirmi un caffè su Ko-fi](https://ko-fi.com/xsauroxplayer).
