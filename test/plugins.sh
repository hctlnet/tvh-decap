#!/bin/bash
# test/plugins.sh <build dir> - the loader: a plugin adds its stage, twice it adds nothing,
# one built for another ABI, a library that is no plugin and stages whose names a chain cannot hold
# are refused, with a warning that says why; what a stage tells of a PMT;
# the external command of ext and its formats; stages and probes on streams made for a case, and what
# the stages count of them (stats()).
B=$1; T=$(mktemp -d); rc=0
ok() { if [ "$2" = "$3" ]; then echo "ok    $1"; else echo "FAIL  $1: got '$2', expected '$3'"; rc=1; fi; }
# what a stage of a chain counted (stats()), as decap-run tells it on stderr: counted <stage> <decap-run
# arguments>, or of what it told into a file: told <stage> <file>
told() { awk -v s="$1:" '$1 == "stats" && $2 == s { sub(/^stats [^ ]* /, ""); print }' "$2"; }
counted() { local st=$1; shift; $B/decap-run --plugins $B/plugins "$@" 2>&1 >/dev/null | told $st -; }
ok "without plugins: the built-in stages" "$($B/decap-run --stages | awk '{print $1}' | tr '\n' ' ')" "bbf-ts gse mpe udp-ts "
ok "with the plugin directory: rtp-mpa is there" "$($B/decap-run --plugins $B/plugins --stages 2>/dev/null | awk '$1 == "rtp-mpa" {print $2 $3 $4}')" "IP->TS"
# the ids of its TS a stage makes up itself, as --stages tells them at the end of its line
own() { $B/decap-run --plugins $B/plugins --stages 2>/dev/null | awk -v n="$1" '$1 == n { sub(/  starts within.*/, ""); if (sub(/.*its own: /, "")) print; else print "none" }'; }
# ... and how long it may take to its first packet ("at once" for a stage that says nothing)
starts() { $B/decap-run --plugins $B/plugins --stages 2>/dev/null | awk -v n="$1" '$1 == n { if (sub(/.*starts within /, "")) print; else print "at once" }'; }
ok "a stage that builds its TS says which ids are its own" "$(own rtp-mpa) / $(own ext)" "TSID ONID / TSID ONID"
ok "a stage that hands a TS on, or gives none, has none of its own" "$(own udp-ts) / $(own bbf-ts) / $(own mpe)" "none / none / none"
ok "a stage that starts a program says how long that may take, the others nothing" "$(starts ext) / $(starts mpe) / $(starts rtp-mpa)" "30000 ms / at once / at once"
ok "a stage that unpacks nothing says so" "$($B/decap-run --plugins $B/plugins --stages 2>/dev/null | grep -c "names only") $($B/decap-run --plugins $B/plugins --stages 2>/dev/null | grep "^sap  *IP -> names only" | wc -l)" "1 1"
# (the DAB stages are built with libdvbdab only)
if [ -e $B/plugins/dab.so ]; then
  ok "the DAB stages make up the original network id only" "$(own dab-edi) / $(own dab-eti) / $(own dab-tsni)" "ONID / ONID / ONID"
fi
ok "plugins loaded twice add nothing the second time" "$($B/decap-run --plugins $B/plugins --plugins $B/plugins --stages 2>&1 | grep -c "refused: a stage of this name is there")" "$(ls $B/plugins/*.so | wc -l)"
mkdir -p $T/p
${CC:-cc} -fPIC -shared -DTVH_DECAP_ABI_OTHER -Iinclude -Isrc -x c -o $T/p/other-abi.so - <<'C'
#include "tvh_decap.h"
const decap_stage_t *const *tvh_decap_stages(int host_abi) { (void)host_abi; return NULL; }
C
echo 'int nothing;' | ${CC:-cc} -fPIC -shared -x c -o $T/p/no-plugin.so -
echo 'no library' > $T/p/broken.so
out=$($B/decap-run --plugins $T/p --stages 2>&1)
# (a line of the loader at level 4 is a warning: decap-run says so)
ok "a plugin that does not serve the ABI is refused, with a warning" "$(echo "$out" | grep -c "^plugin warning: $T/p/other-abi.so: 0 stages; it does not serve this ABI$")" "1"
ok "a library without tvh_decap_stages() is refused, with a warning" "$(echo "$out" | grep -c "^plugin warning: $T/p/no-plugin.so: 0 stages; no tvh_decap_stages()$")" "1"
ok "a library that does not load is told with a warning, and why" "$(echo "$out" | grep -c "^plugin warning: $T/p/broken.so: 0 stages; .*broken.so: ")" "1"
ok "and the built-in stages are still all there are" "$(echo "$out" | grep -c "built in")" "4"
ok "the plugins built here load without a warning, each with its stages" "$($B/decap-run --plugins $B/plugins --stages 2>&1 | grep -c "^plugin warning") $($B/decap-run --plugins $B/plugins --stages 2>&1 | grep -c "^plugin $B/plugins/[a-z0-9-]*\.so: [1-9][0-9]* stages*$")" "0 $(ls $B/plugins/*.so | wc -l)"
# a stage with a name no chain can hold is refused; of two libraries with a stage of a name, the first by name
mkdir -p $T/q
cat > $T/q/stage.c <<'C'
#include "tvh_decap.h"
static void *po ( const decap_host_t *h, decap_found_cb_t f, void *o ) { (void)h; (void)f; (void)o; return 0; }
static void pf ( void *p, const decap_unit_t *u ) { (void)p; (void)u; }
static void pc ( void *p ) { (void)p; }
static void *op ( const decap_host_t *h, const char *a, decap_out_cb_t f, void *o ) { (void)h; (void)a; (void)f; (void)o; return 0; }
static const decap_stage_t s = { .abi = TVH_DECAP_ABI, .size = sizeof(decap_stage_t), .name = NAME, .title = "test",
  .in = DECAP_TS, .out = DECAP_TS, .probe_open = po, .probe_feed = pf, .probe_close = pc, .open = op, .feed = pf, .close = pc };
static const decap_stage_t *const l[] = { &s, 0 };
const decap_stage_t *const *tvh_decap_stages ( int a ) { (void)a; return l; }
C
${CC:-cc} -fPIC -shared -Iinclude -DNAME='"dab air"' -o $T/q/bad-name.so $T/q/stage.c
${CC:-cc} -fPIC -shared -Iinclude -DNAME='"twice"' -o $T/q/b-second.so $T/q/stage.c
${CC:-cc} -fPIC -shared -Iinclude -DNAME='"twice"' -o $T/q/a-first.so $T/q/stage.c
# a library with one good stage and five whose names a chain cannot hold: empty, a blank, a tab, a "/", 32
# characters; and one without stages
sed '/^static const decap_stage_t s = /,$d' $T/q/stage.c > $T/mixed.c
cat >> $T/mixed.c <<'C'
#define S(n) { .abi = TVH_DECAP_ABI, .size = sizeof(decap_stage_t), .name = n, .title = "test", .in = DECAP_TS, \
  .out = DECAP_TS, .probe_open = po, .probe_feed = pf, .probe_close = pc, .open = op, .feed = pf, .close = pc }
static const decap_stage_t s[] = { S(""), S("a b"), S("a\tb"), S("a/b"), S("abcdefghijklmnopqrstuvwxyz012345"), S("fine") };
static const decap_stage_t *const l[] = { &s[0], &s[1], &s[2], &s[3], &s[4], &s[5], 0 };
const decap_stage_t *const *tvh_decap_stages ( int a ) { (void)a; return l; }
C
${CC:-cc} -fPIC -shared -Iinclude -o $T/q/mixed.so $T/mixed.c
sed 's|^static const decap_stage_t \*const l\[\] = .*|static const decap_stage_t *const l[] = { 0 };|' $T/q/stage.c > $T/empty.c
${CC:-cc} -fPIC -shared -Iinclude -DNAME='"unused"' -o $T/q/empty.so $T/empty.c
# ... and a stage built for ABI 3 (its library serves any host)
sed 's|\.abi = TVH_DECAP_ABI|.abi = 3|' $T/q/stage.c > $T/abi3.c
${CC:-cc} -fPIC -shared -Iinclude -DNAME='"older"' -o $T/q/abi3.so $T/abi3.c
out=$($B/decap-run --plugins $T/q --stages 2>&1)
ok "a stage whose name a chain cannot hold is refused, with a warning" "$(echo "$out" | grep -c "^plugin warning: $T/q/bad-name.so: 0 stages; stage 'dab air' refused: its name is none for a chain$")" "1"
ok "of two libraries with a stage of one name the first by name is taken, and the other names it" "$(echo "$out" | awk '$1 == "twice" { print $NF }' | sed 's|.*/||') $(echo "$out" | grep -c "^plugin warning: $T/q/b-second.so: 0 stages; stage 'twice' refused: a stage of this name is there ($T/q/a-first.so)$")" "a-first.so 1"
ok "... the first without a warning" "$(echo "$out" | grep -c "^plugin $T/q/a-first.so: 1 stage$")" "1"
N="its name is none for a chain"
ok "a library with a stage refused: a warning with the stages added and each reason" "$(echo "$out" | grep -c "^plugin warning: $T/q/mixed.so: 1 stage; stage '' refused: $N; stage 'a b' refused: $N; stage 'a?b' refused: $N; stage 'a/b' refused: $N; stage 'abcdefghijklmnopqrstuvwxyz012345' refused: $N$") $(echo "$out" | awk '$1 == "fine" { print $NF }' | sed 's|.*/||')" "1 mixed.so"
ok "a library without stages: a warning" "$(echo "$out" | grep -c "^plugin warning: $T/q/empty.so: 0 stages; it has no stages$")" "1"
ok "a stage built for ABI 3 is refused, with a warning" "$(echo "$out" | grep -c "^plugin warning: $T/q/abi3.so: 0 stages; stage 'older' refused: built for another ABI$")" "1"
# a stream of a PMT that a stage tells as its own (what a host cannot look into: a scrambled service)
ok "PMT: private data with the T2MI descriptor is the t2mi stage's" "$($B/decap-run --plugins $B/plugins --pmt 4096 0x06 7f021100 2>/dev/null)" "t2mi pid=4096"
ok "PMT: ... or with the data broadcast id 0x0123" "$($B/decap-run --plugins $B/plugins --pmt 0x1001 6 0a04656e670066020123 2>/dev/null)" "t2mi pid=4097"

# pid-ts: a TS piped in a PID (data piping). An inner TS wrapped into PID 8001 of a carrier
# (mkpipe.py) is unpacked whole, and found by the probe; the stage counts what it gave.
DR="$B/decap-run --plugins $B/plugins"
python3 - $T/inner.ts <<'PY'
import sys
o=open(sys.argv[1],"wb")
for i in range(400): o.write(bytes([0x47,0x00,0x64,0x10|(i&15)])+bytes([(i+j)&0xff for j in range(184)]))
PY
python3 - $T/carrier.ts <<'PY'
import sys
o=open(sys.argv[1],"wb")
for i in range(500): o.write(bytes([0x47,0x01,0x00,0x10|(i&15)])+bytes(184))
PY
python3 test/mkpipe.py $T/inner.ts $T/carrier.ts 8001 $T/pipe.ts >/dev/null
# how many inner packets came out, and whether they are the inner TS byte for byte
same() { python3 - "$1" "$2" <<'PY'
import sys
a=open(sys.argv[1],"rb").read(); b=open(sys.argv[2],"rb").read(); m=min(len(a),len(b))//188*188
print("%d %s" % (m//188, "yes" if m and a[:m]==b[:m] else "no"))
PY
}
$DR $T/pipe.ts pid-ts pid=8001 > $T/pipe-out.ts 2>/dev/null
ok "pid-ts: an inner TS piped in a PID comes out whole" "$(same $T/inner.ts $T/pipe-out.ts)" "399 yes"
ok "pid-ts: the probe finds the TS in the PID" "$($DR --probe $T/pipe.ts 2>/dev/null | grep -c "^pid-ts pid=8001 -> TS: 399 units")" "1"
ok "PMT: a stream with the data broadcast id of data piping (0x0001) is the pid-ts stage's, whatever its type" "$($DR --pmt 8001 0x90 66020001 2>/dev/null) / $($DR --pmt 8002 0x06 0a04656e67006602000110 2>/dev/null)" "pid-ts pid=8001 / pid-ts pid=8002"
ok "PMT: ... the T2-MI id is not" "$($DR --pmt 8003 0x06 66020123 2>/dev/null)" "t2mi pid=8003"

# BISS: scramble PID 8001 with a test session word (DVB-CSA); the stage descrambles it with
# the same key and unpacks it, the probe without a key finds nothing, a wrong or malformed key gives nothing.
if [ -f /usr/local/include/dvbcsa/dvbcsa.h ]; then
  ${CC:-cc} -I/usr/local/include -o $T/csa-scramble test/csa-scramble.c -L/usr/local/lib -ldvbcsa
  WORD=1122334455667788   # a made-up test control word, not a real key
  $T/csa-scramble $T/pipe.ts 8001 $WORD $T/pipe-enc.ts
  $DR $T/pipe-enc.ts pid-ts "pid=8001;biss=$WORD" > $T/enc-key.ts 2>/dev/null
  ok "pid-ts: a BISS-scrambled PID comes out whole with the key" "$(same $T/inner.ts $T/enc-key.ts)" "399 yes"
  ok "pid-ts: without the key nothing comes of it" "$($DR $T/pipe-enc.ts pid-ts pid=8001 2>/dev/null | wc -c)" "0"
  ok "pid-ts: with a wrong key nothing comes of it" "$($DR $T/pipe-enc.ts pid-ts "pid=8001;biss=0000000000000000" 2>/dev/null | wc -c)" "0"
  ok "pid-ts: the probe does not find a scrambled PID (it has no key)" "$($DR --probe $T/pipe-enc.ts 2>/dev/null | grep -c "^pid-ts")" "0"
  ok "pid-ts: a session word of 12 hex (with check bytes) opens too" "$($DR $T/pipe-enc.ts pid-ts "pid=8001;biss=112233445566" >/dev/null 2>&1; echo rc=$?)" "rc=0"
  ok "pid-ts: a malformed key does not open the stage" "$($DR $T/pipe-enc.ts pid-ts "pid=8001;biss=nothex0" >/dev/null 2>&1; echo rc=$?) $($DR $T/pipe-enc.ts pid-ts "pid=8001;biss=11223344" >/dev/null 2>&1; echo rc=$?)" "rc=2 rc=2"
fi
ok "PMT: private data with another extension descriptor is nobody's" "$($B/decap-run --plugins $B/plugins --pmt 4096 0x06 7f020400 2>/dev/null; echo rc=$?)" "rc=1"
ok "PMT: the T2MI descriptor at another stream type is nobody's" "$($B/decap-run --plugins $B/plugins --pmt 4096 0x1b 7f021100 2>/dev/null; echo rc=$?)" "rc=1"
ok "PMT: a descriptor cut short is not read past its end" "$($B/decap-run --plugins $B/plugins --pmt 4096 0x06 7f0911 2>/dev/null; echo rc=$?)" "rc=1"
ok "PMT: without the plugin no stage tells" "$($B/decap-run --pmt 4096 0x06 7f021100 2>/dev/null; echo rc=$?)" "rc=1"
# udp-ts: the TS groups of an IP stream are found behind any number of groups of other kinds, and
# behind the later fragments of datagrams (no UDP header in them: their bytes are no port)
python3 test/mkgroups.py $T/groups.ts 500 40 8 10
python3 test/mkgroups.py $T/frags.ts 500 40 8 10 frag
ok "udp-ts: TS groups after 40 others are found" "$($B/decap-run --probe $T/groups.ts 2>/dev/null | grep -c " udp-ts 239.3.0")" "8"
ok "udp-ts: ... and after fragments" "$($B/decap-run --probe $T/frags.ts 2>/dev/null | grep -c " udp-ts 239.3.0")" "8"
ok "mpe: a later fragment is no group of its own" "$($B/decap-run --probe $T/frags.ts 2>/dev/null | grep -c "multicast .*, 9 groups (1 udp, 8 ts)")" "1"
# udp-ts: a TS behind a header of the sender is found; pieces of a TS file behind other bytes (FLUTE) are no TS in
# UDP, though one piece alone has its sync bytes in step
python3 test/mkudp.py $T/hdr.ts 500 239.4.0.1 1234 header
python3 test/mkudp.py $T/chance.ts 500 239.4.0.2 1234 chance
ok "udp-ts: a TS behind a header of the sender is found" "$($B/decap-run --probe $T/hdr.ts 2>/dev/null | grep -c " udp-ts 239.4.0.1:1234 -> TS")" "1"
ok "udp-ts: one datagram with sync bytes in step by chance makes no TS of a group" "$($B/decap-run --probe $T/chance.ts 2>/dev/null | grep -c " udp-ts ") $($B/decap-run --probe $T/chance.ts 2>/dev/null | grep -c "1 groups* (1 udp)")" "0 1"
# what mpe and udp-ts count: sections and datagrams, datagrams and packets; of a copy with a packet lost
# (the section of 239.3.0.1 in round 2 cut) and a byte changed (that of round 5 with a wrong CRC-32)
ok "stats: mpe counts the sections and the datagrams" "$(counted mpe $T/groups.ts mpe pid=500 udp-ts 239.3.0.1:1234)" "480 in, 480 out, 0 lost, 0 errors, 0 resyncs"
ok "stats: udp-ts counts the datagrams of its group and the packets" "$(counted udp-ts $T/groups.ts mpe pid=500 udp-ts 239.3.0.1:1234)" "10 in, 70 out, 0 lost, 0 errors, 0 resyncs"
python3 - $T/groups.ts $T/groups-bad.ts <<'PY'
import sys
d = bytearray(open(sys.argv[1], 'rb').read()); out = bytearray(); sec = -1; k = 0
for o in range(0, len(d), 188):
    p = d[o:o + 188]
    if p[1] & 0x40: sec += 1; k = 0
    else: k += 1
    if sec == 2 * 48 + 40 and k == 2: continue
    if sec == 5 * 48 + 40 and k == 1: p[100] ^= 1
    out += p
open(sys.argv[2], 'wb').write(out)
PY
ok "stats: mpe counts a section cut and one with a wrong CRC-32" "$(counted mpe $T/groups-bad.ts mpe pid=500 udp-ts 239.3.0.1:1234)" "479 in, 478 out, 1 lost, 1 errors, 0 resyncs"
ok "stats: ... and udp-ts what came of its group" "$(counted udp-ts $T/groups-bad.ts mpe pid=500 udp-ts 239.3.0.1:1234)" "8 in, 56 out, 0 lost, 0 errors, 0 resyncs"
# mpe: a probe decodes the MPE of 256 PIDs at most, whatever the TS starts sections in
python3 test/mkmpe.py $T/pids.ts 100-399 239.1.2.3 1234 2
ok "mpe: the probe takes 256 PIDs at most" "$($B/decap-run --probe $T/pids.ts 2>/dev/null | grep -c "^mpe pid=")" "256"
# DAB: what libdvbdab logs reaches the log of the host (here: an EDI frame, an AF packet with
# the TAGs *ptr and deti, whose FIC is all zeros: the CRC of its three blocks is wrong)
if [ -e $B/plugins/dab.so ]; then
  python3 test/mkmpe.py $T/fic.ts 500 239.1.2.3 1234 1 "$(python3 -c "
deti = bytes.fromhex('4000ff400000') + bytes(96)
tags = b'*ptr' + (64).to_bytes(4, 'big') + b'DETI' + bytes(4) + b'deti' + (8 * len(deti)).to_bytes(4, 'big') + deti
print((b'AF' + len(tags).to_bytes(4, 'big') + bytes([0, 1, 0x10]) + b'T' + tags).hex())")"
  ok "dab: the aac field is read wherever it is in the address" "$($B/decap-run --plugins $B/plugins $T/fic.ts mpe pid=500 dab-edi "239.1.2.3:1234;aac=latm;x=1" > /dev/null 2>&1; echo rc=$?) / $($B/decap-run --plugins $B/plugins $T/fic.ts mpe pid=500 dab-edi "239.1.2.3:1234;aac=xyz" > /dev/null 2>&1; echo rc=$?)" "rc=0 / rc=2"
  ok "dab: what the library logs goes to the host" "$($B/decap-run --plugins $B/plugins $T/fic.ts mpe pid=500 dab-edi 239.1.2.3:1234 2>&1 >/dev/null | grep -c "^log warning: dvbdab FIC: FIB CRC fail")" "3"
fi
# rtp-mpa: a sender that starts again under its SSRC (the time stamps from 0): a discontinuity at the next PCR
python3 test/mkrtp.py $T/rtp.ts 500 239.1.2.4 5004 100 50
ok "rtp-mpa: a jump of the time stamps is a discontinuity" "$($B/decap-run --plugins $B/plugins $T/rtp.ts mpe pid=500 rtp-mpa 239.1.2.4:5004 2>/dev/null | python3 -c "
import sys
d = sys.stdin.buffer.read(); n = 0
for o in range(0, len(d), 188):
    p = d[o:o + 188]
    n += ((p[1] & 0x1f) << 8 | p[2]) == 0x101 and p[3] & 0x20 and p[4] > 0 and (p[5] & 0x90) == 0x90
print(n)")" "1"
ok "stats: rtp-mpa counts the datagrams of its group and the packets" "$(counted rtp-mpa $T/rtp.ts mpe pid=500 rtp-mpa 239.1.2.4:5004)" "100 in, 430 out, 0 lost, 0 errors, 0 resyncs"
# rtp-av: H.264 and Opus on two ports of a group, the sound from another source after 6 s (the cases of its
# timing are in test/rtp-av.c); built with libavcodec only
if [ -e $B/plugins/rtp-av.so ]; then
  AV="$B/decap-run --plugins $B/plugins"
  python3 test/mkrtpav.py $T/av.ts 500 239.1.2.8 5000 12 6
  ok "rtp-av: a group is found by what its ports carry" "$($AV --probe $T/av.ts 2>/dev/null | grep "rtp-av" | sed 's/.*rtp-av \([0-9.]*\).*bytes; /\1: /')" "239.1.2.8: Opus stereo (port 5002), H.264 High@3.1 1280x720 (port 5000); the audio as AAC"
  $AV --info "name=Feed 1" $T/av.ts mpe pid=500 rtp-av 239.1.2.8 > $T/av.out 2> $T/av.err
  ok "rtp-av: its TS has the video (a parameter set first) and the audio as AAC, no continuity error when a source starts again" "$(python3 test/tsinfo.py $T/av.out pes | sed 's/first pts [0-9]*, //g')" "0x101: 250 units, 000000016764; 0x102: 470 units, adts"
  ok "rtp-av: ... and the name the host knows" "$(python3 test/tsinfo.py $T/av.out sdt | sed "s/.* name //")" "'Feed 1'"
  ok "stats: rtp-av counts the datagrams of its group, the packets and the gap" "$(told rtp-av $T/av.err)" "936 in, 918 out, 0 lost, 1 errors, 0 resyncs"
  ok "rtp-av: an address with a port is refused" "$($AV $T/av.ts mpe pid=500 rtp-av 239.1.2.8:5000 2>&1 >/dev/null | grep -c "the stage 'rtp-av' does not open at")" "1"
fi
# rtp-mpa: AAC as ADTS frames in RTP or as the frames of an audio sync stream of LATM, the clock the sampling
# frequency or 90 kHz (nothing goes out before two packets in a row told which); the serial data of the header
# extension: the UECP frames for every encoder are the stream for RDS
python3 test/mkrtpaac.py $T/aac.ts 500 239.1.2.6 5006 60 1024
python3 test/mkrtpaac.py $T/aac90.ts 500 239.1.2.6 5006 60 1920
python3 test/mkrtpaac.py $T/aacx.ts 500 239.1.2.6 5006 60 2000
python3 test/mkrtpaac.py $T/latm.ts 500 239.1.2.6 5006 60 1920 latm
python3 test/mkrtpaac.py $T/latm48.ts 500 239.1.2.6 5006 60 1024 latm
python3 test/mkrtpaac.py $T/aac2250.ts 500 239.1.2.6 5006 60 1920 rfc2250
ok "rtp-mpa: a group with AAC is found, with its sampling frequency" "$($B/decap-run --plugins $B/plugins --probe $T/aac.ts 2>/dev/null | grep "rtp-mpa" | sed 's/.*bytes; //')" "AAC, 48000 Hz"
ok "rtp-mpa: AAC whose time stamps are no clock of its sampling frequency or of 90 kHz is none" "$($B/decap-run --plugins $B/plugins --probe $T/aac90.ts 2>/dev/null | grep -c "rtp-mpa") $($B/decap-run --plugins $B/plugins --probe $T/aacx.ts 2>/dev/null | grep -c "rtp-mpa")" "1 0"
ok "rtp-mpa: a group with AAC in LATM is found, the sampling frequency from its configuration" "$($B/decap-run --plugins $B/plugins --probe $T/latm.ts 2>/dev/null | grep "rtp-mpa" | sed 's/.*bytes; //')" "AAC (LATM), 48000 Hz"
aacpts() { $B/decap-run --plugins $B/plugins $1 mpe pid=500 rtp-mpa 239.1.2.6:5006 2>/dev/null | python3 -c "
import sys
d = sys.stdin.buffer.read(); a = []; st = set()
for o in range(0, len(d), 188):
    p = d[o:o + 188]; pid = (p[1] & 0x1f) << 8 | p[2]; q = 4 + (1 + p[4] if p[3] & 0x20 else 0)
    if pid == 0x100: st.add(p[17])
    if pid == 0x101 and p[1] & 0x40: a.append(p[q:])
pts = lambda e: (e[9] & 14) << 29 | e[10] << 22 | (e[11] & 0xfe) << 14 | e[12] << 7 | e[13] >> 1
print(sorted('%02x' % x for x in st), len(a), 'frames', a[0][14:16].hex(), 'step', sorted({pts(y) - pts(x) for x, y in zip(a, a[1:])}))"; }
ok "rtp-mpa: AAC in LATM goes out from the first packet whose clock is known, a frame 1920 ticks of the PTS whatever the clock" "$(aacpts $T/latm.ts) / $(aacpts $T/latm48.ts) / $(aacpts $T/aac90.ts)" "['11'] 57 frames 56e0 step [1920] / ['11'] 57 frames 56e0 step [1920] / ['0f'] 59 frames fff1 step [1920]"
ok "rtp-mpa: ADTS frames in the payload type 14 after the header of RFC 2250 are AAC, found and unpacked" "$($B/decap-run --plugins $B/plugins --probe $T/aac2250.ts 2>/dev/null | grep "rtp-mpa" | sed 's/.*bytes; //') / $(aacpts $T/aac2250.ts)" "AAC, 48000 Hz / ['0f'] 59 frames fff1 step [1920]"
$B/decap-run --plugins $B/plugins $T/aac.ts mpe pid=500 rtp-mpa 239.1.2.6:5006 > $T/aac.out 2> $T/aac.err
ok "rtp-mpa: AAC is a TS with ADTS audio and a stream for RDS, a frame 1920 ticks of the PTS" "$(python3 -c "
import sys
d = open(sys.argv[1], 'rb').read(); pes = {0x101: [], 0x102: []}; pmt = None; cur = {}
for o in range(0, len(d), 188):
    p = d[o:o + 188]; pid = (p[1] & 0x1f) << 8 | p[2]; q = 4 + (1 + p[4] if p[3] & 0x20 else 0)
    if pid == 0x100 and pmt is None:
        s = p[5:]; n = 3 + ((s[1] & 15) << 8 | s[2]) - 4; i = 12; pmt = []
        while i < n:
            l = (s[i + 3] & 15) << 8 | s[i + 4]; pmt.append('%02x:%s' % (s[i], s[i + 5:i + 5 + l].hex())); i += 5 + l
    if pid in pes:
        if p[1] & 0x40: pes[pid].append(bytearray())
        pes[pid][-1] += p[q:]
pts = lambda e: (e[9] & 14) << 29 | e[10] << 22 | (e[11] & 0xfe) << 14 | e[12] << 7 | e[13] >> 1
a = pes[0x101]
print(' '.join(pmt), '|', len(a), 'frames', a[0][14:18].hex(), 'step', sorted({pts(y) - pts(x) for x, y in zip(a, a[1:])}), '|', [bytes(e[14:6 + (e[4] << 8 | e[5])]).hex()[-30:] for e in pes[0x102]])" $T/aac.out)" "0f: 89:6b0140 | 59 frames fff14c80 step [1920] | ['4952535420fd012054455854d7f0ff', '055345434f4e4420544558549d9aff']"
ok "stats: rtp-mpa counts a UECP frame that is not whole as an error, none for the frame of another site" "$(told rtp-mpa $T/aac.err)" "60 in, 76 out, 0 lost, 1 errors, 0 resyncs"
# sap: the announcements beside the streams name them - a name is told for the PID, group and port of its
# stream, once, and again when it is another; rtp-mpa names its service as the host tells it
python3 test/mksap.py $T/sap.ts 600
named() { $B/decap-run --plugins $B/plugins --probe $T/sap.ts 2>/dev/null | sed -n "s/^ *sap names \"pid=\($1\) /\1 /p" | tr '\n' '|'; }
ok "sap: an announcement names the stream at its PID, group and port: the session and the information line, one where the other is missing or the same, cut at 64 bytes" "$(named '50[01245]')" "500 239.1.2.6:5006\": First · Radio One|501 239.1.2.7:5007\": Second é|500 239.1.2.6:5006\": First · Radio Uno|504 239.1.2.11:5011\": Same|505 239.1.2.12:5012\": $(printf 'S%.0s' $(seq 40)) · $(printf 'I%.0s' $(seq 20))|"
ok "sap: a name in ISO-8859-1 is told in UTF-8 when the description says so; otherwise a question mark replaces each byte that is not UTF-8" "$(named '50[67]')" "506 239.1.2.13:5013\": Rádio Montanhã|507 239.1.2.14:5014\": R?dio Montanh?|"
ok "sap: a session of several streams names its group, and the stream that is the only one of its kind" "$(named '503\|508')" "503 239.1.2.10\": Two|508 239.1.2.15:5022\": Picture|508 239.1.2.15:5020\": Picture|508 239.1.2.15\": Picture|"
ok "sap: a session with sound in Opus alone names its group, too; the first session at a group does, whatever comes later" "$(named 509)" "509 239.1.2.16:5024\": Sound|509 239.1.2.16\": Sound|509 239.1.2.16:5026\": Beside|"
ok "sap: a session without a name is told by its information line, one at two groups names neither of them" "$(named '51[01]')" "510 239.1.2.17:5030\": By its line|511 239.1.2.19:5034\": Apart|511 239.1.2.18:5032\": Apart|"
ok "sap: nothing is made of the announcements themselves" "$($B/decap-run --plugins $B/plugins --probe $T/sap.ts 2>/dev/null | grep -c "sap [0-9]")" "0"
sdtname() { $B/decap-run --plugins $B/plugins "$@" $T/aac.ts mpe pid=500 rtp-mpa 239.1.2.6:5006 2>/dev/null | python3 test/tsinfo.py /dev/stdin sdt | sed "s/.* name //"; }
ok "rtp-mpa: the service is called as the host says the mux calls the stream, else by its group and port" "$(sdtname --info "name=Radio Uno") / $(sdtname --info "name=Radio É") / $(sdtname)" "'Radio Uno' / 'Radio É' / '239.1.2.6:5006'"
# (a name of 64 bytes - as long as sap makes one - that ends in a character of two bytes, and one of 65 bytes that a cut
# at 64 would split there)
A62=$(printf 'A%.0s' $(seq 62))
ok "rtp-mpa: a name of 64 bytes is the service name whole beside the byte that says it is UTF-8, a longer one is cut at a character" "$(sdtname --info "name=${A62}É") / $(sdtname --info "name=${A62}AÉ")" "'${A62}É' / '${A62}A'"
# the content of a find: datagrams whose first bits look like RTP are none without a session
python3 test/mkmpe.py $T/rtplike.ts 500 239.1.2.5 1234 20 80
ok "mpe: RTP is a session of datagrams in a row, not the first bits of each" "$($B/decap-run --probe $T/rtplike.ts 2>/dev/null | grep -c "1 group (1 udp)") $($B/decap-run --probe $T/rtp.ts 2>/dev/null | grep -c "1 group (1 rtp)")" "1 1"
# T2-MI: whether the signal has one PLP or more each frame says (MATYPE-1), also before any L1. (The
# last packet stays in bbf-ts: it waits for the CRC-8 of its user packet in the next one)
python3 test/mkt2mi.py $T/t2-sis.ts $T/t2-inner.ts 4096 0 f8 2001
python3 test/mkt2mi.py $T/t2-mis.ts $T/t2-inner.ts 4096 3 d8 2001
head -c $((2000 * 188)) $T/t2-inner.ts > $T/t2-out.ts
ok "t2mi: the frames of a signal with one PLP are the single stream, without an L1" "$($B/decap-run --plugins $B/plugins $T/t2-sis.ts t2mi pid=4096 bbf-ts 2>/dev/null | cmp - $T/t2-out.ts && echo same)" "same"
# what t2mi and bbf-ts count: T2-MI packets and frames, frames and packets; of a copy with a packet of the
# PID lost (T2-MI packet 100 cut) and a byte changed (packet 150 with a wrong CRC)
ok "stats: t2mi counts the T2-MI packets and the frames" "$(counted t2mi $T/t2-sis.ts t2mi pid=4096 bbf-ts)" "251 in, 251 out, 0 lost, 0 errors, 0 resyncs"
ok "stats: bbf-ts counts the frames and the packets" "$(counted bbf-ts $T/t2-sis.ts t2mi pid=4096 bbf-ts)" "251 in, 2000 out, 0 lost, 0 errors, 0 resyncs"
python3 - $T/t2-sis.ts $T/t2-bad.ts <<'PY'
import sys
d = bytearray(open(sys.argv[1], 'rb').read()); out = bytearray(); n = -1; k = 0
for o in range(0, len(d), 188):
    p = d[o:o + 188]
    if p[1] & 0x40: n += 1; k = 0
    else: k += 1
    if n == 100 and k == 2: continue
    if n == 150 and k == 1: p[100] ^= 1
    out += p
open(sys.argv[2], 'wb').write(out)
PY
ok "stats: t2mi counts a T2-MI packet lost, one with a wrong CRC, and the starts found again" "$(counted t2mi $T/t2-bad.ts t2mi pid=4096 bbf-ts)" "250 in, 249 out, 1 lost, 1 errors, 2 resyncs"
ok "stats: ... and bbf-ts the frames after a gap, its user packets in step again" "$(counted bbf-ts $T/t2-bad.ts t2mi pid=4096 bbf-ts | sed 's/[0-9]* out/- out/')" "249 in, - out, 2 lost, 0 errors, 2 resyncs"
python3 test/mkt2mi.py $T/t2-mix.ts $T/t2-inner.ts 4096 0 f8 2001 mix
ok "t2mi: of two T2-MI streams in a PID one is taken, not both mixed" "$($B/decap-run --plugins $B/plugins $T/t2-mix.ts t2mi pid=4096 bbf-ts 2>/dev/null | cmp - $T/t2-out.ts && echo same)" "same"
ok "t2mi: ... of one with several each that of its PLP" "$($B/decap-run --plugins $B/plugins $T/t2-mis.ts t2mi pid=4096 bbf-ts stream=3 2>/dev/null | cmp - $T/t2-out.ts && echo same) / $($B/decap-run --plugins $B/plugins $T/t2-mis.ts t2mi pid=4096 bbf-ts 2>/dev/null | wc -c)" "same / 0"
# pid-ts: a packet of the pipe the demodulator marks as wrong (TEI) is left out, not unpacked
python3 test/mkpipe.py $T/t2-inner.ts $T/groups.ts 4242 $T/pipe.ts > /dev/null
python3 -c "
d = bytearray(open('$T/pipe.ts', 'rb').read()); k = 0
for o in range(0, len(d), 188):
    if ((d[o + 1] & 0x1f) << 8 | d[o + 2]) == 4242:
        k += 1
        if k == 50:
            d[o + 1] |= 0x80; d[o + 24:o + 40] = b'\xee' * 16   # (no sync byte of the inner TS there)
open('$T/pipe-tei.ts', 'wb').write(d)"
ok "pid-ts: a packet with TEI is lost, its bytes go nowhere" "$($B/decap-run --plugins $B/plugins $T/pipe-tei.ts pid-ts pid=4242 2>/dev/null | python3 -c "import sys; d = sys.stdin.buffer.read(); print(len(d) > 100 * 188, b'\xee' * 16 in d)")" "True False"
ok "stats: pid-ts counts the packets of its PID and of the pipe" "$(counted pid-ts $T/pipe.ts pid-ts pid=4242)" "2044 in, 2000 out, 0 lost, 0 errors, 0 resyncs"
ok "stats: ... one it left out (TEI) as lost, and the pipe in step again" "$(counted pid-ts $T/pipe-tei.ts pid-ts pid=4242)" "2043 in, 1998 out, 1 lost, 0 errors, 1 resyncs"
# ext: an external command makes the TS of a multicast group (a test command: one packet of PID 256 a datagram)
mkdir -p $T/ext
cat > $T/ext/echo <<'PY'
#!/usr/bin/env python3
import sys
i, o, cc = sys.stdin.buffer, sys.stdout.buffer, 0
while True:
    h = i.read(2)
    if len(h) < 2: break
    d = i.read((h[0] << 8) | h[1])
    o.write((bytes([0x47, 0x01, 0x00, 0x10 | cc]) + d[:184]).ljust(188, b"\xff")); o.flush(); cc = (cc + 1) & 15
PY
chmod 755 $T/ext/echo
printf 'info test stream\n0 a55a\n' > $T/ext/echo.match
python3 test/mkmpe.py $T/mpe.ts 500 239.1.2.3 1234 20 a55a
python3 test/mkmpe.py $T/other.ts 500 239.1.2.3 1234 20 0000
X="env TVH_DECAP_EXT_DIR=$T/ext $B/decap-run --plugins $B/plugins"
$X $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=echo" > $T/out.ts 2> $T/ext.err
ok "stats: ext counts the datagrams of its group and the packets of its command" "$(told ext $T/ext.err)" "20 in, 20 out, 0 lost, 0 errors, 0 resyncs"
ok "ext: the command gets every datagram and its packets come out" "$(stat -c %s $T/out.ts)" "3760"
ok "ext: ... with the payload of the datagrams, in their order" "$(python3 -c "
d = open('$T/out.ts', 'rb').read()
print(all(d[o] == 0x47 and d[o + 4:o + 6] == b'\\xa5\\x5a' and int.from_bytes(d[o + 6:o + 10], 'big') == o // 188 for o in range(0, len(d), 188)))")" "True"
# a command that writes a byte between two packets (before its 11th): the packets after it go out in
# step all the same, and the stage counts that it found them again
sed 's|^    o.write((bytes|    if cc == 10: o.write(b"\\0")\n    o.write((bytes|' $T/ext/echo > $T/ext/junk; chmod 755 $T/ext/junk
$X $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=junk" > $T/junk.ts 2> $T/junk.err
ok "ext: a byte between two packets of a command: the packets after it are whole, in their order" "$(python3 -c "
d = open('$T/junk.ts', 'rb').read()
print(len(d), all(d[o] == 0x47 and d[o + 4:o + 6] == b'\\xa5\\x5a' and int.from_bytes(d[o + 6:o + 10], 'big') == o // 188 for o in range(0, len(d), 188)))")" "3760 True"
ok "stats: ... and ext found them again once" "$(told ext $T/junk.err)" "20 in, 20 out, 0 lost, 0 errors, 1 resyncs"
ok "ext: the probe finds the group by the bytes its command names" "$($X --probe $T/mpe.ts 2>/dev/null | grep -c "ext 239.1.2.3:1234;cmd=echo .*test stream")" "1"
ok "ext: ... and none where the bytes differ" "$($X --probe $T/other.ts 2>/dev/null | grep -c " ext ")" "0"
# ... also when a hundred groups of other kinds came before it (they take no place of the probe's table)
python3 test/mkgroups.py $T/crowd.ts 500 100 1 2 > /dev/null
cat $T/crowd.ts $T/mpe.ts > $T/behind.ts
ok "ext: the probe finds a group that comes after a hundred others" "$($X --probe $T/behind.ts 2>/dev/null | grep -c "ext 239.1.2.3:1234;cmd=echo .*test stream")" "1"
# a command that writes a line of text before its packets ("G" is a sync byte): no packet is made of the text
# (it waits after its first packet: the text and that packet are all the stage has for a while)
sed -e 's|^i, o, cc = \(.*\)$|import time\ni, o, cc = \1\no.write(b"Gateway v1.0\\n"); o.flush()|' -e 's|^\(    o.write((bytes.*\)$|\1\n    if cc == 1: time.sleep(0.3)|' $T/ext/echo > $T/ext/talk; chmod 755 $T/ext/talk
$X $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=talk" > $T/talk.ts 2> $T/talk.err
ok "ext: text before the first packet of a command is no packet" "$(python3 -c "
d = open('$T/talk.ts', 'rb').read()
print(len(d) // 188, all(d[i] == 0x47 and d[i + 1] == 1 and d[i + 2] == 0 for i in range(0, len(d), 188)), [d[i + 3] & 15 for i in range(0, len(d), 188)] == [k & 15 for k in range(len(d) // 188)])")" "20 True True"
ok "ext: a command that is not in the directory is not started" "$($X $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=nosuch" 2>/dev/null | wc -c)" "0"
mkdir -p $T/ext/adir
ok "ext: a directory of the name is no command" "$($X $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=adir" 2>/dev/null | wc -c) / $(printf 'info a dir\n0 a55a\n' > $T/ext/adir.match; $X --probe $T/mpe.ts 2>/dev/null | grep -c "cmd=adir -> TS: told only")" "0 / 1"
rm -f $T/ext/adir.match
ok "ext: a name with a path is no address" "$($X $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=../ext/echo" 2>/dev/null | wc -c)" "0"
# (a command whose packet comes at once: what it writes after its input ended is not taken)
# (twice: the first packet of a command goes out when the one after it is there)
printf '#!/bin/sh\nP=$(printf "G%%-187s" "name=[$TVH_DECAP_SERVICE]")\nprintf "%%s%%s" "$P" "$P"\ncat > /dev/null\n' > $T/ext/name; chmod 755 $T/ext/name
ok "ext: the command gets the name of the service the host knows" "$($X --info "service=Radio One" $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=name" 2>/dev/null | tr -d ' ' | cut -c1-16)" "Gname=[RadioOne]"
ok "ext: ... and none that came along in the environment" "$(TVH_DECAP_SERVICE=stale $X $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=name" 2>/dev/null | tr -d ' ' | cut -c1-8)" "Gname=[]"
# a host that blocks signals in its threads and ignores SIGPIPE (as tvheadend does): the command has them as a shell would
printf '#!/bin/sh\nP=$(printf "G%%-187s" "$(grep -E "^Sig(Blk|Ign)" /proc/$$/status | tr -d "\\t\\n ")")\nprintf "%%s%%s" "$P" "$P"\ncat > /dev/null\n' > $T/ext/sig; chmod 755 $T/ext/sig
blocked() { python3 -c 'import os, signal, sys
signal.signal(signal.SIGPIPE, signal.SIG_IGN)
signal.pthread_sigmask(signal.SIG_BLOCK, set(signal.Signals) - {signal.SIGKILL, signal.SIGSTOP})
os.execvp(sys.argv[1], sys.argv[1:])' "$@"; }
ok "ext: the command gets no blocked or ignored signals of the host" "$(blocked env TVH_DECAP_EXT_DIR=$T/ext $B/decap-run --plugins $B/plugins $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=sig" 2>/dev/null | tr -d ' ' | cut -c1-47)" "GSigBlk:0000000000000000SigIgn:0000000000000000"
# a host that dies without closing the stage (SIGKILL): its command gets SIGTERM all the same
printf '#!/bin/sh\necho $$ > "$EXT_TEST_PIDFILE"\nexec sleep 30\n' > $T/ext/linger; chmod 755 $T/ext/linger
mkfifo $T/fifo
env EXT_TEST_PIDFILE=$T/linger.pid TVH_DECAP_EXT_DIR=$T/ext $B/decap-run --plugins $B/plugins $T/fifo mpe pid=500 ext "239.1.2.3:1234;cmd=linger" > /dev/null 2>&1 &
run=$!
exec 3> $T/fifo
for i in $(seq 30); do cat $T/mpe.ts >&3; done
for i in $(seq 50); do [ -s $T/linger.pid ] && break; sleep 0.1; done
kill -9 $run; wait $run 2>/dev/null
for i in $(seq 20); do kill -0 "$(cat $T/linger.pid)" 2>/dev/null || break; sleep 0.1; done
ok "ext: the command ends with the host that started it" "$(kill -0 "$(cat $T/linger.pid)" 2>/dev/null && echo alive || echo ended)" "ended"
kill "$(cat $T/linger.pid)" 2>/dev/null; exec 3>&-
# a command that is a shell whose child ignores SIGTERM: the group gets SIGKILL, also when the host
# ends at once after closing the stage
printf '#!/bin/sh\nprintf "G%%-187s" x\nsh -c "trap \\"\\" TERM; echo \\$\\$ > $EXT_TEST_PIDFILE; exec sleep 30" &\ncat > /dev/null\n' > $T/ext/stubborn; chmod 755 $T/ext/stubborn
rm -f $T/stubborn.pid
env EXT_TEST_PIDFILE=$T/stubborn.pid TVH_DECAP_EXT_DIR=$T/ext $B/decap-run --plugins $B/plugins $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=stubborn" > /dev/null 2>&1
ok "ext: what is left of the group of a command gets SIGKILL" "$([ -s $T/stubborn.pid ] && { kill -0 "$(cat $T/stubborn.pid)" 2>/dev/null && echo alive || echo ended; })" "ended"
[ -s $T/stubborn.pid ] && kill -9 "$(cat $T/stubborn.pid)" 2>/dev/null
# a command that does not read: the datagrams it did not take are told when the stage closes
printf '#!/bin/sh\nexec sleep 30\n' > $T/ext/deaf; chmod 755 $T/ext/deaf
python3 test/mkmpe.py $T/many.ts 500 239.1.2.3 1234 8000 a55a
$X $T/many.ts mpe pid=500 ext "239.1.2.3:1234;cmd=deaf" 2> $T/deaf.err > /dev/null
ok "ext: the datagrams a command did not take are told" "$(grep -c "ext deaf 239.1.2.3:1234 - [0-9]* datagrams left out" $T/deaf.err)" "1"
ok "stats: ... and counted as errors, the same number: they were received" "$(told ext $T/deaf.err)" "8000 in, 0 out, 0 lost, $(grep -o "[0-9]* datagrams left out" $T/deaf.err | cut -d' ' -f1) errors, 0 resyncs"
# the formats: MicroMPX the stage knows by itself; without its command a format is told only; its provider
python3 test/mkmpe.py $T/mpx.ts 500 239.1.2.3 1234 20 03000000000000007f80
python3 test/mkmpe.py $T/nompx.ts 500 239.1.2.3 1234 20 03000000000000007f81
mkdir -p $T/ext2 $T/ext3
printf '#!/bin/sh\nP=$(printf "G%%-187s" "name=[$TVH_DECAP_SERVICE]provider=[$TVH_DECAP_PROVIDER]")\nprintf "%%s%%s" "$P" "$P"\ncat > /dev/null\n' > $T/ext2/micrompx
chmod 755 $T/ext2/micrompx; cp $T/ext2/micrompx $T/ext2/plain
X2="env TVH_DECAP_EXT_DIR=$T/ext2 $B/decap-run --plugins $B/plugins"
ok "ext: a format the stage knows is found for its command, without a file" "$($X2 --probe $T/mpx.ts 2>/dev/null | grep -c "ext 239.1.2.3:1234;cmd=micrompx -> TS: [0-9]* units.*; FM multiplex in MicroMPX$")" "1"
ok "ext: ... and not what differs in a byte" "$($X2 --probe $T/nompx.ts 2>/dev/null | grep -c " ext ")" "0"
ok "ext: ... without its command it is told only" "$($X --probe $T/mpx.ts 2>/dev/null | grep -c "ext 239.1.2.3:1234;cmd=micrompx -> TS: told only; FM multiplex in MicroMPX - no command \"micrompx\" to decode it$")" "1"
ok "ext: ... also without the directory" "$(env TVH_DECAP_EXT_DIR=$T/none $B/decap-run --plugins $B/plugins --probe $T/mpx.ts 2>/dev/null | grep -c "cmd=micrompx -> TS: told only")" "1"
ok "ext: the command gets the provider its format names" "$($X2 $T/mpx.ts mpe pid=500 ext "239.1.2.3:1234;cmd=micrompx" 2>/dev/null | tr -d ' ' | cut -c1-22)" "Gname=[]provider=[MPX]"
ok "ext: ... the provider of the service the stream is in goes before it" "$($X2 --info "service=Radio One" --info "provider=Some Net" $T/mpx.ts mpe pid=500 ext "239.1.2.3:1234;cmd=micrompx" 2>/dev/null | tr -d ' ' | cut -c1-34)" "Gname=[RadioOne]provider=[SomeNet]"
ok "ext: ... a provider that is blank is none" "$($X2 --info "provider=  " $T/mpx.ts mpe pid=500 ext "239.1.2.3:1234;cmd=micrompx" 2>/dev/null | tr -d ' ' | cut -c1-22)" "Gname=[]provider=[MPX]"
ok "ext: ... none without a format, nor one that came along in the environment" "$(TVH_DECAP_PROVIDER=stale $X2 $T/mpx.ts mpe pid=500 ext "239.1.2.3:1234;cmd=plain" 2>/dev/null | tr -d ' ' | cut -c1-19)" "Gname=[]provider=[]"
printf 'info mine\nprovider Mine\n0 a55a\n' > $T/ext2/micrompx.match
ok "ext: a file of the name goes before what the stage knows" "$($X2 --probe $T/mpe.ts 2>/dev/null | grep -c "ext 239.1.2.3:1234;cmd=micrompx .*; mine$"; $X2 --probe $T/mpx.ts 2>/dev/null | grep -c " ext ")" "1
0"
ok "ext: ... with its provider" "$($X2 $T/mpe.ts mpe pid=500 ext "239.1.2.3:1234;cmd=micrompx" 2>/dev/null | tr -d ' ' | cut -c1-23)" "Gname=[]provider=[Mine]"
printf 'info lonely\n0 a55a\n' > $T/ext3/lonely.match
ok "ext: a file without its command tells only" "$(env TVH_DECAP_EXT_DIR=$T/ext3 $B/decap-run --plugins $B/plugins --probe $T/mpe.ts 2>/dev/null | grep -c "cmd=lonely -> TS: told only; lonely - no command \"lonely\" to decode it$")" "1"
ok "ext: without the directory the probe finds nothing of a format of a file" "$(env TVH_DECAP_EXT_DIR=$T/none $B/decap-run --plugins $B/plugins --probe $T/mpe.ts 2>/dev/null | grep -c " ext ")" "0"
# the files of formats: blanks at the end and a comment behind the bytes are nothing; a file with a line
# that is none is left out, and told; of two formats a group fits, that of the first name
mkdir -p $T/ext4
printf 'info marked stream   \n0 a55a   # the marker\n' > $T/ext4/lenient.match
printf 'info broken\n0 a55aZZ\n' > $T/ext4/broken.match
printf 'info b\n0 a55a\n' > $T/ext4/bbb.match
printf 'info a\n0 a55a\n' > $T/ext4/aaa.match
X4="env TVH_DECAP_EXT_DIR=$T/ext4 $B/decap-run --plugins $B/plugins"
$X4 --probe $T/mpe.ts > $T/ext4.out 2> $T/ext4.err
ok "ext: a format file with a broken line is left out, and told once" "$(grep -c "broken.match in $T/ext4 is left out: line 2 is none of a format" $T/ext4.err)" "1"
ok "ext: ... of two formats that fit, the first by name; the host is told" "$(grep -c "cmd=aaa -> TS: told only; a - no command" $T/ext4.out) $(grep -c "ext: 239.1.2.3:1234 fits more formats than one: aaa is taken" $T/ext4.err)" "1 1"
rm $T/ext4/aaa.match $T/ext4/bbb.match
ok "ext: blanks at the end of a line and a comment behind its bytes are nothing" "$($X4 --probe $T/mpe.ts 2>/dev/null | grep -c "cmd=lenient -> TS: told only; marked stream - no command")" "1"
# nip: a small DVB-NIP stream (test/mknip.py): files sent with FLUTE in the MPE sections of a PID - a service
# list, the service information, a content guide, a logo, and three services as HLS
python3 test/mknip.py $T/nip.ts 600
# (its guide is of today and tomorrow, UTC: the modified Julian date of today, as the EIT has it)
MJD=$(( $(date -u +%s) / 86400 + 40587 ))
NIP="$B/decap-run --plugins $B/plugins"
ok "nip: IP into TS, and it makes up the ids of its TS" "$($NIP --stages 2>/dev/null | awk '$1 == "nip" {print $2 $3 $4}') / $(own nip) / $(starts nip)" "IP->TS / TSID ONID / 20000 ms"
$NIP --probe $T/nip.ts > $T/nip.probe 2> $T/nip.probe.err
ok "nip: the probe finds the services by the group and port of their session, and what they are" "$(grep -c "nip 225.0.0.1:5001 -> TS: .*; HLS 1280x720, 2.0 Mbit/s, TS segments, more variants$" $T/nip.probe) $(grep -c "nip 225.0.0.1:5002 -> TS: .*; HLS 640x360, 1.5 Mbit/s, MP4 fragments$" $T/nip.probe)" "1 1"
ok "nip: a service whose segments are encrypted is told only" "$(grep -c "nip 225.0.0.1:5003 -> TS: told only; HLS 640x360, 1.0 Mbit/s, TS segments, encrypted$" $T/nip.probe)" "1"
ok "nip: no other stage takes the sessions for something else" "$(grep -c -- "-> TS" $T/nip.probe)" "3"
python3 test/mknip.py $T/nip-nif.ts 600 nif
$NIP --probe $T/nip-nif.ts > $T/nipn.probe 2> /dev/null
ok "nip: the carriers of the network information are told only, as they are described (MPE in a service, GSE in an input stream, another network)" "$(grep " carrier=" $T/nipn.probe | sed 's/^ *//' | tr '\n' '|')" "nip carrier=11000000V:3 -> TS: told only; DVB-NIP carrier: DVB-S2 11000.000 MHz V 27.5 MS/s 8PSK 3/4, MPE in service 3 of onid 1 tsid 7|nip carrier=12000000H-5 -> TS: told only; DVB-NIP carrier: DVB-S2X 12000.000 MHz H 30.0 MS/s, GSE in input stream 5|nip carrier=11500000V -> TS: told only; DVB-NIP carrier: DVB-S2X 11500.000 MHz V 20.0 MS/s, GSE in input stream 0, of another network|"
mkdir -p $T/nipside
$NIP --side $T/nipside $T/nip.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip1.ts 2> $T/nip1.err
ok "nip: segments of a TS go out in the order of the playlist, from the first that came whole" "$(python3 test/tsinfo.py $T/nip1.ts marks)" "2:40 3:40 4:40 5:40 6:40 7:40 8:40"
ok "nip: ... behind an SDT that names the service as the service list does, and without the tables the segments had there" "$(python3 test/tsinfo.py $T/nip1.ts sdt) / $(python3 test/tsinfo.py $T/nip1.ts pids)" "tsid 7 onid 0xff01 sid 3 provider 'Test & Co' name 'One' / 0x0:7 0x11:7 0x12:22 0x100:7 0x101:280 0x102:7"
ok "nip: the content guide of the service is its EIT schedule: a segment each three hours, the empty ones too" "$(python3 test/tsinfo.py $T/nip1.ts eit | head -1)" "sections 50/0 50/8 50/16 50/24 50/32 50/40 50/48 50/56 50/64 50/72 50/80 50/88 50/96; last [96] seg-last [0, 8, 16, 24] last-table ['50']; ids [(3, 7, 65281)]"
ok "nip: ... its events in each language they are described in (character references undone), the genre of the scheme of DVB, the long text in pieces" "$(python3 test/tsinfo.py $T/nip1.ts eit | sed -n 2,3p | tr '\n' '|')" "$MJD 010000+010000 eng:'News & Weather' '' fra:'Journal et météo' 'En bref.' genre 21 long eng:14|$MJD 020000+013000 eng:'The Film' 'Part two' genre 4b long eng:679|"
ok "nip: ... an event without a time or without a description is left out, and that is said" "$(python3 test/tsinfo.py $T/nip1.ts eit | wc -l) $(grep -c "guide of 3 events in 13 sections; 1 without a description left out, 0 had no room" $T/nip1.err)" "4 1"
ok "nip: the logo of the service goes to the host as it was sent" "$(ls $T/nipside | tr '\n' ' ')$(python3 -c "
import sys
d = open('$T/nipside/logo-3-0x0.png', 'rb').read(); print(len(d), d[:4] == b'\x89PNG')")" "logo-3-0x0.png 95 True"
ok "stats: nip counts the datagrams of the stream and the packets, nothing lost" "$(told nip $T/nip1.err)" "413 in, 330 out, 0 lost, 0 errors, 0 resyncs"
python3 test/mknip.py $T/nip-lf.ts 600 low-first
$NIP $T/nip-lf.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip1l.ts 2> $T/nip1l.err
ok "nip: of several variants the one of the highest rate is taken, also when the playlist of a lower one came first" "$(python3 test/tsinfo.py $T/nip1l.ts marks) / $(grep -o "HLS variant [0-9x]* [0-9.]* Mbit/s" $T/nip1l.err | tr '\n' '|')" "2:40 3:40 4:40 5:40 6:40 7:40 8:40 / HLS variant 320x180 0.5 Mbit/s|HLS variant 1280x720 2.0 Mbit/s|"
$NIP $T/nip.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nip2.ts 2> $T/nip2.err
ok "nip: MP4 fragments become PES: every sample an access unit, video and audio by their times" "$(python3 test/tsinfo.py $T/nip2.ts pes)" "0x100: 50 units, first pts 1080000, h264; 0x101: 94 units, first pts 1080480, adts"
ok "nip: ... in a TS of its own, with PAT and PMT twice a second" "$(python3 test/tsinfo.py $T/nip2.ts pids)" "0x0:4 0x11:2 0x100:50 0x101:94 0x1000:4"
ok "nip: a service the list has another manifest for is called by the note of the service information, and has no guide" "$(python3 test/tsinfo.py $T/nip2.ts sdt)" "tsid 5002 onid 0xff01 sid 1 provider '' name 'Second one'"
python3 test/mknip.py $T/nip-usd.ts 600 usd
$NIP $T/nip-usd.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nip2u.ts 2> $T/nip2u.err
$NIP $T/nip-usd.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip1u.ts 2> $T/nip1u.err
ok "nip: ... or by the name in its service description of 3GPP, the English one, when nothing is noted on it; the service list goes before that" "$(python3 test/tsinfo.py $T/nip2u.ts sdt) / $(python3 test/tsinfo.py $T/nip1u.ts sdt | grep -o "name .*")" "tsid 5002 onid 0xff01 sid 1 provider '' name 'Two & more' / name 'One'"
python3 test/mknip.py $T/nip-usd2.ts 600 usd usd-two
$NIP $T/nip-usd2.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nip2v.ts 2> /dev/null
ok "nip: ... and a second file of service descriptions does not take away the names of the first" "$(python3 test/tsinfo.py $T/nip2v.ts sdt | grep -o "name .*")" "name 'Two & more'"
$NIP --info "name=By hand" $T/nip.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip1n.ts 2> /dev/null
ok "nip: what the host calls the service goes before every name of the stream, the provider stays" "$(python3 test/tsinfo.py $T/nip1n.ts sdt | grep -o "provider .*")" "provider 'Test & Co' name 'By hand'"
python3 test/mknip.py $T/nip-subdir.ts 600 subdir
$NIP $T/nip-subdir.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nip2s.ts 2> $T/nip2s.err
ok "nip: segments in a directory of their own beside the media playlist are taken as well" "$(python3 test/tsinfo.py $T/nip2s.ts pes)" "0x100: 50 units, first pts 1080000, h264; 0x101: 94 units, first pts 1080480, adts"
python3 test/mknip.py $T/nip-sa.ts 600 same-audio
$NIP $T/nip-sa.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nip2a.ts 2> $T/nip2a.err
ok "nip: an audio rendition at the address of the variant is in its segments: video alone goes out" "$? / $(python3 test/tsinfo.py $T/nip2a.ts pes)" "0 / 0x100: 50 units, first pts 1080000, h264"
python3 test/mknip.py $T/nip-ss.ts 600 same-segments
$NIP $T/nip-ss.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nip2b.ts 2> $T/nip2b.err
ok "nip: ... and an audio playlist that lists the segments of the video has no audio of its own" "$? / $(python3 test/tsinfo.py $T/nip2b.ts pes) / $(told nip $T/nip2b.err)" "0 / 0x100: 50 units, first pts 1080000, h264 / 413 in, 60 out, 0 lost, 0 errors, 0 resyncs"
python3 test/mknip.py $T/nip-er.ts 600 empty-run
$NIP $T/nip-er.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nip2c.ts 2> $T/nip2c.err
ok "nip: a run of samples that have no size gives nothing, whatever its count: the other segments go out" "$? / $(python3 test/tsinfo.py $T/nip2c.ts pes)" "0 / 0x100: 25 units, first pts 1170000, h264; 0x101: 94 units, first pts 1080480, adts"
ok "nip: the encrypted service gives nothing, and says why" "$($NIP $T/nip.ts mpe pid=600 nip 225.0.0.1:5003 2>$T/nip3.err | wc -c) $(grep -c "is encrypted (EXT-X-KEY): nothing is made of it" $T/nip3.err)" "0 1"
python3 test/mknip.py $T/nip-lose.ts 600 lose
$NIP $T/nip-lose.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip4.ts 2> $T/nip4.err
ok "nip: for a segment that does not come whole the one of that number of another variant goes out: nothing lost, the counters go on" "$(python3 test/tsinfo.py $T/nip4.ts marks | tr '\n' ' ')/ $(told nip $T/nip4.err)" "2:40 3:40 4:5 5:40 6:40 7:40 8:40 / 412 in, 295 out, 0 lost, 0 errors, 0 resyncs"
ok "nip: ... told when it begins and when the segments of the variant come again" "$(grep -c "One: segments of its variant do not come (from number 4 on): those of 320x180 go out" $T/nip4.err) $(grep -c "One: the segments of its variant come again" $T/nip4.err)" "1 1"
python3 test/mknip.py $T/nip-both.ts 600 lose-both
$NIP $T/nip-both.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip6.ts 2> $T/nip6.err
ok "nip: a segment no variant has whole is left out, counted and told with what came of it; the counters show the gap" "$(python3 test/tsinfo.py $T/nip6.ts marks | grep -c "continuity error") $(python3 test/tsinfo.py $T/nip6.ts marks | tail -1) / $(told nip $T/nip6.err) / $(grep -c "a segment did not come whole, 8 of its 9 symbols" $T/nip6.err) $(grep -c "One: nothing goes out for the segment of the number 4 (320x180: did not come)" $T/nip6.err)" "4 2:40 3:40 5:40 6:40 7:40 8:40 / 411 in, 280 out, 1 lost, 0 errors, 0 resyncs / 1 1"
python3 test/mknip.py $T/nip-late.ts 600 late
$NIP $T/nip-late.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip9.ts 2> $T/nip9.err
ok "nip: a segment that comes whole long after it was listed goes out, and is given up by nothing while it goes" "$? / $(python3 test/tsinfo.py $T/nip9.ts marks | tr '\n' ' ')/ $(told nip $T/nip9.err)" "0 / 2:40 3:40 4:40 5:40 6:40 7:40 8:40 / 413 in, 330 out, 0 lost, 0 errors, 0 resyncs"
python3 test/mknip.py $T/nip-stall.ts 600 stall
$NIP $T/nip-stall.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip7.ts 2> $T/nip7.err
ok "nip: a variant whose segments and playlist stand still for a while: the numbers go on by the other variant, nothing lost" "$(python3 test/tsinfo.py $T/nip7.ts marks | tr '\n' ' ')/ $(told nip $T/nip7.err | sed 's/^[0-9]* in, [0-9]* out, //')" "2:40 3:40 4:5 5:5 6:40 7:40 8:40 / 0 lost, 0 errors, 0 resyncs"
python3 test/mknip.py $T/nip-restart.ts 600 restart
$NIP $T/nip-restart.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip8.ts 2> $T/nip8.err
ok "nip: a presentation that starts anew (its numbers begin again) goes on with the first segment that is here, and that is told" "$(python3 test/tsinfo.py $T/nip8.ts marks | tail -1) / $(grep -c "One: its presentation started anew" $T/nip8.err)" "2:40 3:40 4:40 26:40 27:40 28:40 / 1"
python3 test/mknip.py $T/nip-reuse.ts 600 restart reuse
$NIP $T/nip-reuse.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip11.ts 2> $T/nip11.err
ok "nip: ... and so it does when its segments have the names of those that went out before it started anew" "$(python3 test/tsinfo.py $T/nip11.ts marks | tail -1)" "2:40 3:40 4:40 26:40 27:40 28:40"
# (the first segment that went out before is the second of the sender, which begins anew with the first: that one
# goes out before a table lists the next one)
python3 test/mknip.py $T/nip-prompt.ts 600 restart reuse prompt
$NIP $T/nip-prompt.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip12.ts 2> $T/nip12.err
ok "nip: ... also when those that went out before were not the first ones of the sender" "$(python3 test/tsinfo.py $T/nip12.ts marks | tail -1) / $(told nip $T/nip12.err)" "2:40 3:40 4:40 26:40 27:40 28:40 / 422 in, 280 out, 0 lost, 0 errors, 0 resyncs"
python3 test/mknip.py $T/nip-jump.ts 600 jump
timeout 60 $NIP $T/nip-jump.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip10.ts 2> $T/nip10.err
ok "nip: numbers that jump far ahead are one gap, told once: the segments go on" "$? / $(python3 test/tsinfo.py $T/nip10.ts marks | tail -1) / $(grep -c "nothing goes out" $T/nip10.err) $(grep -c "One: nothing goes out for the numbers 6 to 1099511627781 (no list has them)" $T/nip10.err) / $(told nip $T/nip10.err)" "0 / 2:40 3:40 4:40 5:40 6:40 7:40 8:40 / 1 1 / 413 in, 330 out, 1 lost, 0 errors, 0 resyncs"
# (the other variant numbers its segments 5000 higher than the one taken, at the same times)
python3 test/mknip.py $T/nip-count.ts 600 count
$NIP $T/nip-count.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip13.ts 2> $T/nip13.err
ok "nip: the numbers of a variant that counts otherwise are not taken for those of the variant taken: nothing lost, no gap" "$(python3 test/tsinfo.py $T/nip13.ts marks) / $(told nip $T/nip13.err) / $(grep -c "nothing goes out" $T/nip13.err)" "2:40 3:40 4:40 5:40 6:40 7:40 8:40 / 413 in, 330 out, 0 lost, 0 errors, 0 resyncs / 0"
python3 test/mknip.py $T/nip-count-stall.ts 600 count stall
$NIP $T/nip-count-stall.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip14.ts 2> $T/nip14.err
python3 test/mknip.py $T/nip-count-lose.ts 600 count lose
$NIP $T/nip-count-lose.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip15.ts 2> $T/nip15.err
ok "nip: ... it stands in by the times of its segments, while the variant taken stands still and for a segment that did not come whole" "$(python3 test/tsinfo.py $T/nip14.ts marks | tr '\n' ' ')/ $(told nip $T/nip14.err | sed 's/^[0-9]* in, [0-9]* out, //') / $(python3 test/tsinfo.py $T/nip15.ts marks | tr '\n' ' ')/ $(told nip $T/nip15.err | sed 's/^[0-9]* in, [0-9]* out, //')" "2:40 3:40 4:5 5:5 6:40 7:40 8:40 / 0 lost, 0 errors, 0 resyncs / 2:40 3:40 4:5 5:40 6:40 7:40 8:40 / 0 lost, 0 errors, 0 resyncs"
python3 test/mknip.py $T/nip-renum.ts 600 renumber
$NIP $T/nip-renum.ts mpe pid=600 nip 225.0.0.1:5001 > $T/nip5.ts 2> $T/nip5.err
ok "nip: a sender that numbers its file tables anew loses nothing: a table is known again by its number and its content" "$(python3 test/tsinfo.py $T/nip5.ts marks) / $(told nip $T/nip5.err) / $(grep -q "file table(s) came under a number another one had" $T/nip5.err && echo told)" "2:40 3:40 4:40 5:40 6:40 7:40 8:40 / 413 in, 330 out, 0 lost, 0 errors, 0 resyncs / told"
# ... and the stream of another sender (mknip.py split): the master playlist of a presentation in a session of its
# own, tables that leave what a file is cut into to its packets, source blocks, a TOI of 48 bits, two service lists
python3 test/mknip.py $T/nip-split.ts 600 split
$NIP --probe $T/nip-split.ts > $T/nips.probe 2> $T/nips.probe.err
ok "nip: a presentation whose master playlist comes in another session is found at the session of its segments" "$(grep -c "nip 226.0.0.1:6003 -> TS: .*; HLS 1280x720, 2.0 Mbit/s, TS segments$" $T/nips.probe) $(grep -c "nip 226.0.0.2:6103 -> TS: .*; HLS 1280x720, 2.0 Mbit/s, TS segments$" $T/nips.probe) $(grep -c -- "-> TS" $T/nips.probe)" "1 1 2"
$NIP $T/nip-split.ts mpe pid=600 nip 226.0.0.1:6003 > $T/nips1.ts 2> $T/nips1.err
ok "nip: files whose packets say what they are cut into (the table does not), in source blocks, with a TOI of 48 bits: nothing lost" "$(python3 test/tsinfo.py $T/nips1.ts marks) / $(told nip $T/nips1.err)" "2:40 3:40 4:40 5:40 6:40 7:40 8:40 / 891 in, 315 out, 0 lost, 0 errors, 0 resyncs"
ok "nip: a service list that has the manifest as the text of the delivery parameters names the service" "$(python3 test/tsinfo.py $T/nips1.ts sdt)" "tsid 7 onid 0xff01 sid 3 provider 'Split & Co' name 'Four'"
ok "nip: a guide named by its directory and sent packed, for a service the schedules call by its identifier" "$(python3 test/tsinfo.py $T/nips1.ts eit | sed -n 2,3p | tr '\n' '|')" "$MJD 060000+003000 und:'Morning' '' long und:14|$MJD 120000+003000 und:'Noon' '' long und:11|"
$NIP $T/nip-split.ts mpe pid=600 nip 226.0.0.2:6103 > $T/nips2.ts 2> $T/nips2.err
ok "nip: a service of the second list whose master playlist comes late starts with the segment that comes then" "$(python3 test/tsinfo.py $T/nips2.ts marks) / $(python3 test/tsinfo.py $T/nips2.ts sdt) / $(grep -c "Five: 1 events of the guide" $T/nips2.err)" "3:40 4:40 5:40 6:40 7:40 8:40 / tsid 7 onid 0xff01 sid 3 provider 'Split & Co' name 'Five' / 1"
python3 test/mknip.py $T/nip-nolen.ts 600 split no-length
$NIP $T/nip-nolen.ts mpe pid=600 nip 226.0.0.1:6003 > $T/nipl.ts 2> $T/nipl.err
ok "nip: a packed guide whose table does not say its length is put together by what its packets say" "$(python3 test/tsinfo.py $T/nipl.ts eit | sed -n 2,3p | tr '\n' '|')" "$MJD 060000+003000 und:'Morning' '' long und:14|$MJD 120000+003000 und:'Noon' '' long und:11|"
python3 test/mknip.py $T/nip-room.ts 600 split room
$NIP $T/nip-room.ts mpe pid=600 nip 226.0.0.1:6003 > $T/nipr.ts 2> $T/nipr.err
ok "nip: room for a file that takes its shape is made by giving up one that holds bytes, not that file: one given up" "$(python3 test/tsinfo.py $T/nipr.ts marks) / $(told nip $T/nipr.err)" "2:40 3:40 4:40 5:40 6:40 7:40 8:40 / 895 in, 315 out, 1 lost, 0 errors, 0 resyncs"
# (beside the fifth segment, half sent, a segment of 40 MB being collected and a packed playlist whose table does not
# say its length - its packets say 60 MB)
python3 test/mknip.py $T/nip-over.ts 600 split oversize
$NIP $T/nip-over.ts mpe pid=600 nip 226.0.0.1:6003 > $T/nipo.ts 2> $T/nipo.err
ok "nip: a file whose table does not say its length is given up when its packets say more than a file of its kind may have, before it takes room: nothing else is" "$(python3 test/tsinfo.py $T/nipo.ts marks) / $(told nip $T/nipo.err)" "2:40 3:40 4:40 5:40 6:40 7:40 8:40 / 893 in, 315 out, 0 lost, 0 errors, 0 resyncs"
# nip and MPEG-DASH: Two as an MPD and its segments only (test/mknip.py dash), and as both HLS and DASH (dash-both)
python3 test/mknip.py $T/nip-dash.ts 600 dash
$NIP --probe $T/nip-dash.ts > $T/nipd.probe 2> /dev/null
ok "nip: the probe finds a service of DASH by the session of its segments, which their template tells" "$(grep -c "nip 225.0.0.1:5002 -> TS: .*; DASH 640x360, 1.5 Mbit/s, MP4 fragments$" $T/nipd.probe)" "1"
$NIP $T/nip-dash.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nipd.ts 2> $T/nipd.err
ok "nip: ... and makes PES of its representations as of the renditions of HLS, named as the service list names its MPD" "$(python3 test/tsinfo.py $T/nipd.ts pes) / $(grep -c "nip: Two, DASH variant 640x360 1.5 Mbit/s of 1, audio in segments of its own" $T/nipd.err)" "0x100: 50 units, first pts 1080000, h264; 0x101: 94 units, first pts 1080480, adts / 1"
python3 test/mknip.py $T/nip-both.ts 600 dash-both
$NIP --probe $T/nip-both.ts > $T/nipb.probe 2> /dev/null
ok "nip: a service that comes as HLS and as DASH in one session is one, told as HLS and the other said" "$(grep -c "nip 225.0.0.1:5002 -> TS: .*; HLS 640x360, 1.5 Mbit/s, MP4 fragments, also as DASH$" $T/nipb.probe) $(grep -c "nip 225.0.0.1:5002" $T/nipb.probe)" "1 1"
$NIP $T/nip-both.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nipb1.ts 2> $T/nipb1.err
$NIP $T/nip-both.ts mpe pid=600 nip "225.0.0.1:5002;format=dash" > $T/nipb2.ts 2> $T/nipb2.err
ok "nip: ... a run takes HLS of it, and DASH with format=dash - the same access units" "$(grep -oE ", (HLS|DASH) variant" $T/nipb1.err | tail -1 | grep -oE "HLS|DASH") $(grep -oE ", (HLS|DASH) variant" $T/nipb2.err | tail -1 | grep -oE "HLS|DASH") / $(python3 test/tsinfo.py $T/nipb1.ts pes) / $(python3 test/tsinfo.py $T/nipb2.ts pes)" "HLS DASH / 0x100: 50 units, first pts 1080000, h264; 0x101: 94 units, first pts 1080480, adts / 0x100: 50 units, first pts 1080000, h264; 0x101: 94 units, first pts 1080480, adts"
# (the segments named by their time, which picture and sound count each in its own base)
python3 test/mknip.py $T/nip-time.ts 600 dash dash-time
$NIP $T/nip-time.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nipt.ts 2> $T/nipt.err
ok "nip: DASH with \$Time\$: the audio of a segment is the one that starts with it - the same access units" "$(python3 test/tsinfo.py $T/nipt.ts pes) / $(grep -oE "[0-9]+ lost" $T/nipt.err | tail -1)" "0x100: 50 units, first pts 1080000, h264; 0x101: 94 units, first pts 1080480, adts / 0 lost"
# (eight segments, the first one before the MPD was read; the numbers begin anew before the sixth, which shows with the seventh)
for w in restart back; do
  python3 test/mknip.py $T/nip-$w.ts 600 dash dash-$w
  $NIP $T/nip-$w.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nipw.ts 2> $T/nipw.err
  ok "nip: DASH whose numbers begin anew (dash-$w): it goes on with the second segment after that" "$(python3 test/tsinfo.py $T/nipw.ts pes | tail -1) / $(grep -c "its presentation started anew" $T/nipw.err)" "0x100: 150 units, first pts 1080000, h264; 0x101: 282 units, first pts 1080480, adts / 1"
done
# (78 segments, and from the 71st on every table lists all video segments so far again: more than the list of a
# representation keeps. That is no restart, and the TS has no break)
python3 test/mknip.py $T/nip-long.ts 600 dash dash-long
$NIP $T/nip-long.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nipw.ts 2> $T/nipw.err
ok "nip: DASH whose tables list more segments than the list keeps: the old ones listed again are no restart" "$(python3 test/tsinfo.py $T/nipw.ts pes | tail -1) / $(grep -c "its presentation started anew" $T/nipw.err)" "0x100: 1925 units, first pts 1080000, h264; 0x101: 3619 units, first pts 1080480, adts / 0"
# (four segments come late, in a table that lists a newer one first: no restart either, and none of them is lost)
python3 test/mknip.py $T/nip-late.ts 600 dash dash-late
$NIP $T/nip-late.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nipw.ts 2> $T/nipw.err
ok "nip: DASH segments that a table lists late, behind a newer one, are no restart" "$(python3 test/tsinfo.py $T/nipw.ts pes | tail -1) / $(grep -c "its presentation started anew" $T/nipw.err)" "0x100: 175 units, first pts 1080000, h264; 0x101: 329 units, first pts 1080480, adts / 0"
# (the segments before the playlists that list them: the representations have no places of the playlists)
python3 test/mknip.py $T/nip-reps.ts 600 dash-both reps=5 dash-first
$NIP $T/nip-reps.ts mpe pid=600 nip 225.0.0.1:5002 > /dev/null 2> $T/nipv.err
python3 test/mknip.py $T/nip-cenc.ts 600 dash-both cenc dash-first
$NIP $T/nip-cenc.ts mpe pid=600 nip 225.0.0.1:5002 > $T/nipc.ts 2> $T/nipc.err
ok "nip: a DASH of many representations, or an encrypted one, that is seen first does not take the place of HLS" "$(grep -oE ", (HLS|DASH) variant" $T/nipv.err | tail -1 | grep -oE "HLS|DASH") $(grep -oE ", (HLS|DASH) variant" $T/nipc.err | tail -1 | grep -oE "HLS|DASH") / $(python3 test/tsinfo.py $T/nipc.ts pes)" "HLS HLS / 0x100: 50 units, first pts 1080000, h264; 0x101: 94 units, first pts 1080480, adts"
# nip: streams of a service with one irregularity each (test/mknipcase.py), seen from other senders or allowed by the
# standards. The checks compare the segments that come out, what is lost, and what the log says
irr() { python3 test/mknipcase.py $T/irr.ts 600 $1 && $NIP $T/irr.ts mpe pid=600 nip 225.0.0.1:5001 > $T/irr.out 2> $T/irr.err; }
came() { python3 test/tsinfo.py $T/irr.out marks | tail -1; }
gaps() { python3 test/tsinfo.py $T/irr.out marks | grep -c "continuity error on PID 0x101"; }
es() { python3 test/tsinfo.py $T/irr.out es | grep -v "continuity error" | sed 's/: stream id /:/; s/ units, / /; s/ shown before they are decoded, / /; s/ breaks//' | tr '\n' '|'; }
lost() { told nip $T/irr.err | sed 's/^[0-9]* in, [0-9]* out, //; s/, 0 resyncs$//'; }
says() { grep -c "nip: .*$1" $T/irr.err; }
irr own-restart
ok "nip: a variant that counts from 0 again, while the other one goes on, is taken again" "$(came) / $(lost) / $(says "its presentation started anew")" "3:40 4:40 5:5 7:40 8:40 9:40 10:40 11:40 12:40 13:40 / 0 lost, 0 errors / 1"
irr empty-list
ok "nip: a presentation that starts anew with an empty playlist goes on with its first segment" "$(came) / $(gaps) $(says "its presentation started anew")" "3:40 4:40 6:40 7:40 8:40 9:40 10:40 11:40 12:40 13:40 / 1 1"
irr step-back
ok "nip: a sender that goes on with numbers that are in the list of the one before is a new start, too" "$(came) / $(gaps) $(says "its presentation started anew")" "3:40 4:40 5:40 6:40 7:40 8:40 10:40 11:40 12:40 13:40 14:40 15:40 16:40 17:40 18:40 / 1 1"
irr key
ok "nip: segments that are encrypted for a while leave one gap, and those after them go out again" "$(came) / $(gaps) $(lost) / $(says "is encrypted (EXT-X-KEY): nothing is made of it") $(says "is not encrypted any more")" "3:40 4:40 5:40 10:40 11:40 12:40 13:40 / 1 0 lost, 0 errors / 1 1"
irr in-turn
ok "nip: segments whose file names are used again are new ones" "$(came | wc -w) $(gaps) / $(lost)" "37 0 / 0 lost, 0 errors"
irr many
ok "nip: of ten variants the one of the highest rate is taken, though its playlist comes last" "$(came)" "3:40 4:40 5:40 6:40 7:40 8:40 9:40"
irr late-variant
ok "nip: a service whose highest variant sends nothing yet begins with the next one and changes over later" "$(came) / $(gaps) $(lost)" "2:5 3:5 4:5 5:5 6:5 7:5 8:5 9:5 10:40 11:40 12:40 13:40 14:40 15:40 16:40 17:40 18:40 / 0 0 lost, 0 errors"
irr renamed
ok "nip: when the master playlist gives the variants other addresses, the service goes on there" "$(came) / $(says "its variant is not sent any more")" "3:40 4:40 5:40 6:40 12:40 13:40 14:40 15:40 / 1"
irr ts-audio
ok "nip: audio in transport stream segments of its own is not put in, and the log says so once" "$(came) / $(says "it has audio in transport stream segments of its own")" "3:40 4:40 5:40 6:40 7:40 8:40 9:40 / 1"
# (of the PES: the stream id, the units, those shown before they are decoded, the breaks in time, the parameter sets)
irr b-pictures
ok "nip: no picture is shown before it is decoded, whatever the fragments say of it" "$(es)" "0x100:e0, 175 0 0, sps 42c01eaa|0x101:c0, 329 0 0|"
irr new-init
ok "nip: a new initialisation segment under an old name is read again: new parameter sets, and times in its scale" "$(es) / $(lost)" "0x100:e0, 250 0 1, sps 42c01eaa 640028bb|0x101:c0, 470 0 1| / 0 lost, 0 errors"
irr codecs
ok "nip: a variant whose sound cannot be read ranks below one of a lower rate whose sound can" "$(es) / $(says "HLS variant 640x360 1.5 Mbit/s of 2")" "0x100:e0, 175 0 0, sps 42c01eaa|0x101:c0, 329 0 0| / 1"
irr radio
ok "nip: a service without a picture has the stream id of audio" "$(es)" "0x100:c0, 329 0 0|"
irr beside
ok "nip: the segments of variants that are not taken are not lost, also when they lie beside the others" "$(es) / $(lost)" "0x100:e0, 525 0 0, sps 42c01eaa|0x101:c0, 987 0 0| / 0 lost, 0 errors"
irr audio-count
ok "nip: audio that numbers its segments differently goes with the video of the same time" "$(es) / $(lost)" "0x100:e0, 175 0 0, sps 42c01eaa|0x101:c0, 329 0 0| / 0 lost, 0 errors"
irr mp4-names
ok "nip: a segment is what its playlist says, whatever its name ends with" "$(es)" "0x100:e0, 175 0 0, sps 42c01eaa|0x101:c0, 329 0 0|"
irr mp4-lose
ok "nip: a fragment that does not come whole is one gap, which the counters show" "$(es) / $(gaps) $(lost)" "0x100:e0, 250 0 1, sps 42c01eaa|0x101:c0, 470 0 1| / 1 1 lost, 0 errors"
irr one-file
ok "nip: video and audio in one file both go out" "$(es)" "0x100:e0, 175 0 0, sps 42c01eaa|0x101:c0, 329 0 0|"
irr dash-anew
ok "nip: DASH numbers that begin anew are noticed, also when another representation shows it first" "$(es) / $(says "its presentation started anew")" "0x100:e0, 450 0 1, sps 42c01eaa| / 1"
# (the guide, one line for each version of its sections: the day from today, the time and the name of an event)
titles() { python3 test/tsinfo.py $T/irr.out titles | tr '\n' '|'; }
irr guide-days
ok "nip: a guide of several documents, which come at the same time, is one schedule" "$(titles) / $(says "One: guide of 21 events in 56 sections")" "version 1: $(for d in 0 1 2 3 4 5 6; do for h in 20 21 22; do echo -n "$d $h:00 Day $d at $h, "; done; done | sed 's/, $//')| / 1"
irr guide-edition
ok "nip: another edition of a document takes the place of the old one when it has come whole, not before" "$(titles)" "version 1: 0 20:00 Day 0 at 20, 0 21:00 Day 0 at 21, 0 22:00 Day 0 at 22, 1 20:00 Day 1 at 20, 1 21:00 Day 1 at 21, 1 22:00 Day 1 at 22|version 2: 0 20:00 New 20, 0 22:00 New 22, 1 20:00 Day 1 at 20, 1 21:00 Day 1 at 21, 1 22:00 Day 1 at 22|"
irr guide-overlap
ok "nip: where two documents differ about the same hours the newer one counts, unless it has no titles for them" "$(titles)" "version 1: 0 18:00 Old 18, 0 19:00 Old 19, 0 20:00 Old 20, 0 21:00 Old 21, 0 22:00 Old 22|version 2: 0 18:00 Old 18, 0 19:00 New 19, 0 20:00 New 20, 0 22:00 Old 22|"
irr guide-exchange
ok "nip: a document put together from two editions cannot be unpacked: it is collected anew, and the log says so" "$(titles) / $(says "came whole and cannot be unpacked: it is collected anew")" "version 1: 0 20:00 New 20, 0 21:00 New 21, 0 22:00 New 22| / 1"
irr guide-cut
ok "nip: a document that is cut in another way from some point on still comes whole" "$(titles)" "version 1: 0 20:00 Day 20, 0 21:00 Day 21, 0 22:00 Day 22|"
ok "nip: a format that is neither hls nor dash is refused" "$($NIP $T/nip-both.ts mpe pid=600 nip "225.0.0.1:5002;format=mp4" 2>&1 >/dev/null | grep -c "does not open at")" "1"
ok "nip: an address that is no group and port is refused" "$($NIP $T/nip.ts mpe pid=600 nip nonsense 2>&1 >/dev/null | grep -c "the stage 'nip' does not open at 'nonsense'")" "1"
rm -rf $T; exit $rc
