# Streams tvh-decap was tested with

The streams below come by satellite. They were received with
[tvheadend-ng](https://github.com/hctlnet/tvheadend), which makes them sub-muxes
through the stages of tvh-decap 0.7.1 and its plugins, and scanned there on
2026-12-14: the chain gave a transport stream, and the scan read its tables
(PAT, SDT, PMTs) to the end.

- **Chain** is the way from the transponder to the stream, as tvheadend-ng and
  `decap-run` write it.
- **Services** are the services the scan found, with the names they send.
- Frequencies and symbol rates are those a TBS 6909X with the Neumo driver
  locked on, rounded.
- DAB ensembles have a list of their own, in libdvbdab:
  [docs/tested-muxes.md](https://github.com/hctlnet/libdvbdab/blob/main/docs/tested-muxes.md).

## DVB-NIP (`nip`)

Services of DVB-NIP (ETSI TS 103 876), HLS or MPEG-DASH over FLUTE, with the name,
logo and programme guide the stream sends. **Presentation** is what the probe
found.

### 13°E 12207 H, 27500 kS/s, DVB-S2 8PSK 3/4: MPE, PID 7021

| Chain | Service | Presentation |
| --- | --- | --- |
| `mpe pid=7021 / nip 225.80.232.177:50043` | France 24 English | HLS 1280x720, 2.6 Mbit/s, MP4 fragments |
| `mpe pid=7021 / nip 225.80.232.177:50044` | Al Maghribia HD | HLS 854x480, 1.7 Mbit/s, TS segments, more variants |
| `mpe pid=7021 / nip 225.80.232.177:50045` | Arryadia HD | HLS 854x480, 2.1 Mbit/s, TS segments |
| `mpe pid=7021 / nip 225.80.232.177:50046` | Athaqafia HD | HLS 854x480, 1.1 Mbit/s, TS segments, more variants |
| `mpe pid=7021 / nip 225.80.232.177:50063` | Al Aoula | HLS 1280x720, 2.7 Mbit/s, TS segments |

### 13°E 12379.5 V, 30000 kS/s, DVB-S2 8PSK 5/6: MPE, PID 300

| Chain | Service | Presentation |
| --- | --- | --- |
| `mpe pid=300 / nip 224.1.1.100:16003` | Rai CRITS promo | HLS 720x406, 1.2 Mbit/s, TS segments |
| `mpe pid=300 / nip 224.1.1.101:16103` | Rai Storia | HLS 720x406, 1.2 Mbit/s, TS segments |
| `mpe pid=300 / nip 224.1.1.102:16203` | Rai Scuola | HLS 720x406, 1.2 Mbit/s, TS segments |
| `mpe pid=300 / nip 224.1.1.103:16301` | Inverto | HLS 1280x720, 4.0 Mbit/s, TS segments |

### 19.2°E 11141.4 H, 23499 kS/s, DVB-S2 8PSK 3/4: GSE

| Chain | Service | Presentation |
| --- | --- | --- |
| `gse / nip 224.0.46.1:46001` | B1 | – |
| `gse / nip 224.0.46.2:46002` | B1 | HLS 1280x720, 6.3 Mbit/s, MP4 fragments, more variants, also as DASH |
| `gse / nip 224.0.48.10:48011` | C1 | HLS 854x480, 1.6 Mbit/s, MP4 fragments, also as DASH |
| `gse / nip 224.0.48.1:48001` | B2 | HLS 1280x720, 6.3 Mbit/s, MP4 fragments, more variants, also as DASH |
| `gse / nip 224.0.48.21:48021` | SES Demo | HLS 1280x720, 2.0 Mbit/s, MP4 fragments, also as DASH |

### 19.2°E 12441 V, 27500 kS/s, DVB-S2 8PSK 3/5: GSE

| Chain | Service | Presentation |
| --- | --- | --- |
| `gse / nip 224.1.1.101:16101` | SES 1 | HLS 1920x1080, 6.0 Mbit/s, TS segments |
| `gse / nip 224.1.1.102:16201` | SES 2 | HLS 1920x1080, 6.0 Mbit/s, TS segments |
| `gse / nip 224.1.1.103:16301` | SES 3 | HLS 1920x1080, 6.0 Mbit/s, TS segments |
| `gse / nip 224.1.1.104:16401` | SES 4 | HLS 1920x1080, 4.0 Mbit/s, TS segments |

## A TS in UDP multicast (`udp-ts`)

Transport streams sent as UDP to a multicast group, in MPE or GSE.

| Transponder | Chain | Services |
| --- | --- | --- |
| 0.8°W 11049 V, 3500 kS/s, DVB-S2 QPSK 2/5 | `bbf-ts / mpe pid=1022 / udp-ts 228.5.6.8:1234` | Síminn (the signal names it only Service01) |
| 33°E 11239.7 V, 31428 kS/s, DVB-S2 32APSK 7/9 | `gse stream=1 / udp-ts 239.239.10.10:1234` | Service01 |
| 33°E 11239.7 V, 31428 kS/s, DVB-S2 32APSK 7/9 | `gse stream=1 / udp-ts 239.239.10.6:1234` | Service01 |
| 33°E 11239.7 V, 31428 kS/s, DVB-S2 32APSK 7/9 | `gse stream=1 / udp-ts 239.239.10.7:1234` | Service01 |
| 36°E 11520.8 H, 12380 kS/s, DVB-S2 16APSK 7/15 | `gse / udp-ts 238.1.1.10:1234` | BBC NEWS |
| 37.5°W 12665.4 H, 25713 kS/s, DVB-S2 QPSK 2/3 | `gse stream=1 / udp-ts 239.239.10.10:1234` | Service01 |
| 37.5°W 12665.4 H, 25713 kS/s, DVB-S2 QPSK 2/3 | `gse stream=1 / udp-ts 239.239.10.6:1234` | Service01 |
| 37.5°W 12665.4 H, 25713 kS/s, DVB-S2 QPSK 2/3 | `gse stream=1 / udp-ts 239.239.10.7:1234` | Service01 |
| 42°E 12422 H, 30000 kS/s, DVB-S QPSK 3/4 | `mpe pid=520 / udp-ts 239.10.0.1:1001` | GRT TV |

On 0.8°W the TS is in the generic BBFrames of a single stream (`bbf-ts` without a
stream number); the operator is not named in the signal, the stream is
described as Síminn's elsewhere. On 33°E and 37.5°W the GSE is in input stream 1
of a multistream carrier.

## A TS piped in a PID (`pid-ts`): Hispasat 30°W

Hispasat carries the transport streams for the terrestrial transmitters of Spain
(TDT), each in a PID of a transponder (data piping, EN 301 192). All 53 of them
below were scanned.

| Transponder | PIDs (services) | Services, for example |
| --- | --- | --- |
| 11222 H, 30000 kS/s, DVB-S2 8PSK 3/4 | 2025 (11), 2026 (11), 2027 (11), 2028 (11), 2035 (11), 2036 (11), 2037 (11), 2038 (11), 2050 (8), 2060 (3) | La 1 HD, RNE Extremadura, Radio 5 RNE, RNE La Rioja, RNE Murcia, RNE Valencia, 24h HD, Clan HD, … |
| 11302 H, 30000 kS/s, DVB-S2 8PSK 3/4 | 2270 (8), 2271 (11), 2272 (11), 2273 (11), 2274 (11), 2281 (11), 2282 (11), 2283 (11), 2284 (11) | 24h HD, Clan HD, La 2 HD, Radio 4 RNE, Radio Clasica HQ RNE, Radio Exterior RNE, Radio3 HQ RNE, tdp HD, … |
| 11347.5 H, 20858 kS/s, DVB-S2 8PSK 3/4 | 2302 (2), 2303 (4), 2305 (1), 2306 (1), 2308 (9) | Canal Extremadura Radio, Canal Extremadura TV, A7, TVG TDT-Sat, CyL7, 3CatInfo, CatMusic, CatRadio, … |
| 11382 H, 30000 kS/s, DVB-S2 8PSK 3/4 | 2520 (7), 2521 (11), 2522 (11), 2523 (11), 2524 (11), 2531 (11), 2532 (11), 2533 (11), 2534 (11) | 24h HD, Clan HD, Radio Clasica HQ RNE, Radio Exterior RNE, Radio3 HQ RNE, tdp HD, La 1 HD, La 2 HD, … |
| 11502.1 V, 10200 kS/s, DVB-S2 8PSK 3/4 | 801 (4) | A7, A8, R. Langreo, RPA |
| 11653.1 H, 19680 kS/s, DVB-S2 8PSK 3/4 | 301 (12), 303 (5) | 24h HD, Clan HD, La 1 HD, La 2 HD, RNE Canarias, Radio 5 RNE Las Palmas, Radio 5 RNE Tenerife, Radio Clasica HQ RNE, … |
| 11674.9 H, 15750 kS/s, DVB-S2 8PSK 3/4 | 420 (8), 421 (11), 423 (11), 431 (11), 433 (11) | 24h HD, Clan HD, La 2 HD, Radio 4 RNE, Radio Clasica HQ RNE, Radio Exterior RNE, Radio3 HQ RNE, tdp HD, … |
| 12548.5 V, 29600 kS/s, DVB-S2 8PSK 3/4 | 701 (10), 702 (5), 703 (5) | BOM RADIO, CADENA 100, DMAX, Inolvidable FM, RADIO MARCA, RADIO MARIA, SQUIRREL, SQUIRREL2, … |
| 12583.1 V, 16900 kS/s, DVB-S2 8PSK 3/4 | 8008 (1) | T2-MI (see below) |
| 12599.8 V, 10200 kS/s, DVB-S2 8PSK 3/4 | 8009 (6) | Canarias Radio La Autonomica, Radio Marca Regional, TV CANARIA |
| 12631 V, 30000 kS/s, DVB-S2 8PSK 3/4 | 8001 (11), 8002 (5), 8003 (9) | 24h HD, Clan HD, La 1 HD, La 2 HD, Radio 5 RNE, Radio Clasica HQ RNE, Radio Exterior RNE, Radio Nacional de España, … |
| 12671 V, 30000 kS/s, DVB-S2 8PSK 3/4 | 8000 (1), 8004 (13), 8005 (5), 8006 (11) | ALERTA, DIAL, DKISS, HIT FM, Kiss FM, LA SÉPTIMA, LOS40, LOS40 Classic, … |

PID 8008 on 12583.1 V carries T2-MI, see below.

## T2-MI (`t2mi`)

The PLP of a T2-MI stream as a transport stream; the stream itself may be in an
input stream of a multistream transponder or in a TS piped in a PID.

| Transponder | Chain | Services |
| --- | --- | --- |
| 16°E 11401.8 V, 17500 kS/s, DVB-S2 8PSK 3/4 | `t2mi pid=4095 / bbf-ts` | 7: ATV, BN TV, N1, NOVA BH, O Kanal, O Music, … |
| 23.5°E 12285.1 V, 30000 kS/s, DVB-S2 8PSK 2/3 | `t2mi pid=4096 / bbf-ts` | 10: TECT5, TECT6, TECT7, Армія ТБ, Культура, МЕGOGO СПОРТ, … |
| 23.5°E 12285.1 V, 30000 kS/s, DVB-S2 8PSK 2/3 | `t2mi pid=4097 / bbf-ts` | 12: DSNS Informed |
| 30°W 12583.1 V, 16900 kS/s, DVB-S2 8PSK 3/4 | `pid-ts pid=8008 / t2mi pid=4096 / bbf-ts` | 5: A3 UHD, La 1 UHD, La 2 UHD, RNE Accesible, Telecinco UHD |
| 39°E 11760.9 H, 16514 kS/s, DVB-S2 8PSK 5/6 | `t2mi pid=4096 / bbf-ts` | 10: ALPHA ΚΥΠΡΟΥ HD, ANT1 HD, Capital, Extra, Omega Channel HD, SIGMA HD |
| 39°E 11779.1 H, 16515 kS/s, DVB-S2 8PSK 5/6 | `t2mi pid=4096 / bbf-ts` | 11: HS6, HTV 4K, HTV HD, Kanali 6, Plus, ΒΕΡΓΙΝΑ ΚΥΠΡΟΥ HD |
| 4.8°E 12072.7 H, 30000 kS/s, DVB-S2 8PSK 2/3 | `t2mi pid=4096 / bbf-ts` | 10: TECT5, TECT6, TECT7, Армія ТБ, Культура, МЕGOGO СПОРТ, … |
| 4.8°E 12072.7 H, 30000 kS/s, DVB-S2 8PSK 2/3 | `t2mi pid=4097 / bbf-ts` | 12: DSNS Informed |
| 5°W 12606 V, 35294 kS/s, DVB-S2 8PSK 2/3 | `bbf-ts stream=5 / t2mi pid=4096 / bbf-ts` | 19: Italiana, RTV San Marino, Rai 1 (provvisorio), Rai 2 (provvisorio), Rai 3 (provvisorio), Rai 4, … |
| 9°E 12149.4 V, 31400 kS/s, DVB-S2 16APSK 2/3 | `bbf-ts stream=90 / t2mi pid=4196 / bbf-ts` | 3: 20Mediaset HD, Italia1 HD, Rete4 HD |

## An external command (`ext`): MicroMPX on 5°W

FM multiplex signals (MPX) in MicroMPX, UDP in MPE, decoded by an external command
(`micrompx`, see [docs/ext.md](ext.md)); each becomes one radio service.

| Transponder | Chain | Service |
| --- | --- | --- |
| 11455.8 H, 2548 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=511 / ext 239.0.10.51:5051;cmd=micrompx` | RTL |
| 11455.8 H, 2548 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=541 / ext 239.0.10.54:5054;cmd=micrompx` | EUROPE1 |
| 11455.8 H, 2548 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=551 / ext 239.0.10.55:5055;cmd=micrompx` | RFM |
| 11455.8 H, 2548 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=561 / ext 239.0.10.56:5056;cmd=micrompx` | EUROPE2 |
| 11460.8 H, 5780 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=521 / ext 239.0.10.52:5052;cmd=micrompx` | RTL2 |
| 11460.8 H, 5780 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=531 / ext 239.0.10.53:5053;cmd=micrompx` | FUN |
| 11478.9 H, 3167 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=8130 / ext 233.0.0.1:52000;cmd=micrompx` | Oui FM |

## Audio in RTP (`rtp-mpa`)

Radio sent as MPEG audio or AAC in RTP to a multicast group, in MPE. The names
on 30°W come from the SAP announcements of the sender; the streams on 0.8°W
(on the same carrier as Síminn) send no names and are named by their address.

| Transponder | Chain | Service | Audio |
| --- | --- | --- | --- |
| 0.8°W 11049 V, 3500 kS/s, DVB-S2 QPSK 2/5 | `bbf-ts / mpe pid=512 / rtp-mpa 228.5.6.7:1234` | 228.5.6.7:1234 | MPEG-1 Layer III |
| 0.8°W 11049 V, 3500 kS/s, DVB-S2 QPSK 2/5 | `bbf-ts / mpe pid=512 / rtp-mpa 228.5.6.7:2345` | 228.5.6.7:2345 | MPEG-1 Layer III |
| 0.8°W 11049 V, 3500 kS/s, DVB-S2 QPSK 2/5 | `bbf-ts / mpe pid=512 / rtp-mpa 228.5.6.7:3456` | 228.5.6.7:3456 | MPEG-1 Layer III |
| 0.8°W 11049 V, 3500 kS/s, DVB-S2 QPSK 2/5 | `bbf-ts / mpe pid=512 / rtp-mpa 228.5.6.7:4567` | 228.5.6.7:4567 | MPEG-1 Layer III |
| 0.8°W 11049 V, 3500 kS/s, DVB-S2 QPSK 2/5 | `bbf-ts / mpe pid=512 / rtp-mpa 228.5.6.7:5678` | 228.5.6.7:5678 | MPEG-1 Layer III |
| 0.8°W 11049 V, 3500 kS/s, DVB-S2 QPSK 2/5 | `bbf-ts / mpe pid=512 / rtp-mpa 228.5.6.7:6789` | 228.5.6.7:6789 | MPEG-1 Layer III |
| 30°W 12529.4 V, 1009 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=1001 / rtp-mpa 230.0.0.1:10100` | Radio_Comercial | AAC, 32000 Hz |
| 30°W 12529.4 V, 1009 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=1002 / rtp-mpa 230.0.0.2:10100` | Radio_M80 | AAC, 48000 Hz |
| 30°W 12529.4 V, 1009 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=1003 / rtp-mpa 230.0.0.3:10100` | Radio_Cidade | AAC, 48000 Hz |
| 30°W 12529.4 V, 1009 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=1004 / rtp-mpa 230.0.0.4:10100` | Radio_Smooth | AAC, 48000 Hz |
| 30°W 12529.4 V, 1009 kS/s, DVB-S2 QPSK 3/4 | `mpe pid=1005 / rtp-mpa 230.0.0.5:10100` | Radio_Vodafone | AAC, 48000 Hz |
| 30°W 12549.5 H, 777 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=2001 / rtp-mpa 230.0.0.1:20001` | SER-CAT | AAC (LATM), 48000 Hz |
| 30°W 12549.5 H, 777 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=2002 / rtp-mpa 230.0.0.2:20002` | 40 Principales-CAT | AAC (LATM), 48000 Hz |
| 30°W 12549.5 H, 777 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=2003 / rtp-mpa 230.0.0.3:20003` | 40CLS-CAT | AAC (LATM), 48000 Hz |
| 30°W 12549.5 H, 777 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=2004 / rtp-mpa 230.0.0.4:20004` | DIAL-CAT | AAC (LATM), 48000 Hz |
| 30°W 12566.5 H, 1480 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=1001 / rtp-mpa 229.0.0.1:10001` | SER-MAD | AAC (LATM), 48000 Hz |
| 30°W 12566.5 H, 1480 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=1002 / rtp-mpa 229.0.0.2:10002` | 40 Principales-MAD | AAC (LATM), 48000 Hz |
| 30°W 12566.5 H, 1480 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=1003 / rtp-mpa 229.0.0.3:10003` | 40CLS-MAD | AAC (LATM), 48000 Hz |
| 30°W 12566.5 H, 1480 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=1004 / rtp-mpa 229.0.0.4:10004` | DIAL-MAD | AAC (LATM), 48000 Hz |
| 30°W 12566.5 H, 1480 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=1005 / rtp-mpa 229.0.0.5:10005` | OLE-MAD | AAC (LATM), 48000 Hz |
| 30°W 12566.5 H, 1480 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=1006 / rtp-mpa 229.0.0.6:10006` | 40Urban-MAD | AAC (LATM), 48000 Hz |
| 30°W 12566.5 H, 1480 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=1007 / rtp-mpa 229.0.0.7:10007` | SER7-MAD | AAC (LATM), 48000 Hz |
| 30°W 12566.5 H, 1480 kS/s, DVB-S2 QPSK 2/3 | `mpe pid=1008 / rtp-mpa 229.0.0.8:10008` | CH8-MAD | AAC (LATM), 48000 Hz |
