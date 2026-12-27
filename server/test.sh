#!/bin/bash
# Runs the server in throwaway PHP containers and checks it. Needs Docker. Touches nothing outside a temporary folder.
D=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); N=e4test$$; bad=0
trap 'docker rm -f $N >/dev/null 2>&1; docker run --rm -v "$T:/t" php:8.3-apache rm -rf /t/www; rm -rf "$T"' EXIT
mkdir $T/www; cp -r $D/{index.php,api.php,admin.php,relay.php,test-relay.php,config.php,lib,data,.htaccess} $T/www/; rm -f $T/www/data/*.sqlite*; echo "<?php return ['relay_address' => 'relay.test'];" > $T/www/config.local.php; chmod -R a+rwX $T/www
for f in index.php api.php admin.php config.php relay.php lib/store.php lib/games.php; do docker run --rm -v "$D:/s:ro" php:7.4-cli php -l /s/$f | grep -q '^No syntax' || { echo "FAIL 7.4 syntax $f"; bad=1; }; done &
docker run -d --name $N -p 127.0.0.1::80 -v "$T/www:/var/www/html" php:8.3-apache sh -c "sed -i 's/AllowOverride None/AllowOverride All/' /etc/apache2/apache2.conf; exec apache2-foreground" >/dev/null
U=http://127.0.0.1:$(docker port $N 80 | head -1 | sed 's/.*://'); for i in $(seq 40); do curl -s $U/api.php >/dev/null && break; sleep .25; done; wait
is() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: got [$2] want [$3]"; bad=1; fi; }
api() { curl -s "$@" $U/api.php; }; line() { sed -n "$1p"; }
T300=4072c00000000000
sub() { c="${4-1:i:$3,2:d:$T300,3:i:7}"; api -H "X-E4-Key: $1" -d do=submit -d board=$2 -d rating=$3 --data-urlencode "cols=$c"; }
A=$(api -d do=register -d name=Alice | line 2 | cut -f2); B=$(api -d do=register -d 'name=Bob 2' | line 2 | cut -f2)
docker exec -u www-data $N sh -c 'php admin.php trust 1; php admin.php trust 2' >/dev/null
is 'key length' ${#A} 64
is 'name taken, any case' "$(api -d do=register -d name=ALICE)" 'error name taken'
is 'bad name' "$(api -d do=register --data-urlencode 'name=<b>x' | cut -c1-11)" 'error name:'
is 'register by GET' "$(curl -s "$U/api.php?do=register&name=Eve")" 'error use POST'
is 'first score' "$(sub $A 8 1000 | line 2)" 1
is 'better score' "$(sub $B 8 5000 | line 2)" 1
is 'worse score keeps best' "$(sub $B 8 10 >/dev/null; api -G -d do=top -d board=8 | tail -n +2 | tr '\t\n' ' ;')" "2;1 2 5000 Bob 2 1:i:5000,2:d:$T300,3:i:7;2 1 1000 Alice 1:i:1000,2:d:$T300,3:i:7;"
is 'large score' "$(sub $A 9 9007199254740993 >/dev/null; api -G -d do=top -d board=9 | line 3 | cut -f3)" 9007199254740993
is 'around' "$(api -G -H "X-E4-Key: $A" -d do=around -d board=8 -d count=1 | line 3 | cut -f4)" Alice
is 'around, no score' "$(api -G -H "X-E4-Key: $A" -d do=around -d board=10 | wc -l)" 2
is 'unknown key' "$(sub $(printf '0%.0s' {1..64}) 8 1 '')" 'error unknown player'
is 'negative score' "$(sub $A 8 -5 '')" 'error score out of range'
is 'overflowing score' "$(sub $A 8 99999999999999999999 '')" 'error bad rating'
is 'bad columns' "$(sub $A 8 5 "1:i:5';--")" 'error bad columns'
is 'unknown board' "$(sub $A 99 5 '')" 'error unknown board'
is 'array instead of text' "$(api -d 'do[]=top')" 'error bad do'
is 'columns of another board' "$(sub $A 8 5 1:i:5,2:i:3)" 'error columns do not fit the board'
is 'column twice' "$(sub $A 8 5 1:i:5,1:i:5,2:d:$T300,3:i:1)" 'error columns do not fit the board'
is 'score differs from its column' "$(sub $A 8 6 1:i:5,2:d:$T300,3:i:1)" 'error columns do not fit the score'
is 'score without columns' "$(sub $A 8 6 '')" 'error columns do not fit the score'
is 'no play time' "$(sub $A 8 5 1:i:5,2:d:0000000000000000,3:i:1)" 'error columns do not fit the board'
is 'time not a number' "$(sub $A 8 5 1:i:5,2:d:7ff8000000000000,3:i:1)" 'error bad columns'
is '6 minutes in the 5 minute mode' "$(sub $A 16 5 1:i:5,2:d:4076800000000000,3:i:1)" 'error columns do not fit the board'
is 'rating does not match' "$(sub $A 14 99000000 1:i:99000000,2:d:4051a86b58425631)" 'error columns do not fit the score'
is 'injection in board' "$(curl -s "$U/api.php?do=top&board=8%20OR%201=1")" 'error bad board'
is 'renamed' "$(api -H "X-E4-Key: $A" -d do=rename -d name=Alicia)" ok
for p in config.php config.local.php admin.php relay.php lib/store.php lib/games.php data/scores.sqlite data/; do is "hidden $p" "$(curl -s -o /dev/null -w '%{http_code}' $U/$p)" 403; done
page() { curl -s "$U/$1"; }
is 'page order' "$(page '?board=8' | grep -oE 'class="name">[^<]+' | cut -d'>' -f2 | tr '\n' ',')" 'Bob 2,Alicia,'
is 'page number format' "$(page '?board=8' | grep -c '5,000')" 1
is 'page play rating' "$(sub $A 14 70631551 1:i:70631551,2:d:4051a86b58425631 >/dev/null; page '?board=14' | grep -oE 'class="score">[^<]+' | cut -d'>' -f2)" 70.63
is 'page weekly is separate' "$(page '?board=8&weekly=1' | grep -c 'No scores yet')" 1
is 'page default board' "$(page '' | grep -oE '<h2>[^<]+')" '<h2>E4 Unlimited: Stage 1'
is 'page unknown board' "$(curl -s -o /dev/null -w '%{http_code}' "$U/?board=99")" 404
is 'page hostile input' "$(page '?board=%3Cscript%3E&page=%22%3E%3Cscript%3E' | grep -c '<script')" 0
is 'page array input' "$(curl -s -o /dev/null -w '%{http_code}' "$U/?board[]=8&page[]=2&weekly[]=1")" 200
is 'page policy' "$(curl -sI "$U/" | grep -ci "^content-security-policy: default-src 'none'")" 1
is 'every board opens' "$(for b in 8 9 10 11 16 17 18 19 14 15 20 31; do for w in '' '&weekly=1'; do curl -s -o /dev/null -w '%{http_code}\n' "$U/?board=$b$w"; done; done | grep -c 200)" 24
is 'ban hides' "$(docker exec $N php admin.php ban 2 >/dev/null; api -G -d do=top -d board=8 | tail -n +2 | cut -f1,4 | tr '\t\n' ' ;')" '1;1 Alicia;'
is 'banned cannot submit' "$(sub $B 8 9 '')" 'error banned'
for i in $(seq 25); do sub $A 11 $i ; done > $T/flood; is 'submit limit' "$(grep -c 'too many' $T/flood | awk '{print ($1>=5)}')" 1
for i in 1 2 3 4; do api -d do=register -d name=Flood$i; done > $T/reg; is 'register limit' "$(tail -1 $T/reg)" 'error too many requests'
docker exec -u www-data $N php -r 'require "lib/store.php"; $c=require "config.php"; $c["registrations_per_hour"]=99; $n=time(); $s=new Store($c, $n-9000); foreach(["Old","Fast"] as $x) echo $s->register($x,"q$x")[1],"\n"; $s=new Store($c); echo $s->register("New","qn")[1],"\n";' > $T/h; H=($(cat $T/h)); adm() { docker exec -u www-data $N php admin.php "$@"; }
is 'fair score counts' "$(sub ${H[0]} 10 1463278234117 1:i:1463278234117,2:d:4086300000000000,3:i:1187 | line 2)" 1
is 'too many points a second is held' "$(sub ${H[1]} 10 90000000000000000 | line 2)" 0
is 'held is not shown' "$(api -G -d do=top -d board=10 | wc -l)" 3
is 'a much better player is not held' "$(sub ${H[1]} 11 900000000000000 | line 2)" 1
docker exec -u www-data $N php -r 'require "lib/store.php"; $c=require "config.php"; $c["registrations_per_hour"]=99; $s=new Store($c, time()-9000); $s->execute("BEGIN"); for($i=0;$i<20;$i++){$t=$s->register("Many$i","m$i")[1]; $s->submit($t,15,1000+$i,"1:i:".(1000+$i).",2:i:1");} $s->execute("COMMIT");'
is 'a thousand times the best is held' "$(sub ${H[1]} 28 1100000 1:i:1100000,2:i:1 | line 2)" 0
is 'a hundred times the best is not' "$(sub ${H[0]} 15 101900 1:i:101900,2:i:1 | line 2)" 1
is 'longer than registered is held' "$(sub ${H[2]} 10 1000 | line 2)" 0
is 'reasons' "$(adm held | cut -f6 | sort | tr '\n' ';')" 'far above the best;longer than the player has been registered;too many points for its time;'
F=$(adm held | awk -F'\t' '$2=="Fast"{print $1; exit}' | cut -d' ' -f2); W=$(adm held | awk -F'\t' '$2=="New"{print $1; exit}' | cut -d' ' -f2)
is 'approve' "$(adm approve $F)" '2 approved'
is 'approved is shown' "$(api -G -d do=top -d board=10 | line 3 | cut -f4)" Fast
is 'reject' "$(adm reject $W; api -G -d do=top -d board=10 | grep -c New)" '1 rejected
0'
is 'trusted is not held' "$(adm trust $W >/dev/null; sub ${H[2]} 10 2000 | line 2)" 3
docker exec -u www-data $N php -r 'require "lib/store.php"; $c=require "config.php"; $c["registrations_per_hour"]=99; $s=new Store($c); foreach(["Lost","Lost-1234"] as $x) echo implode(" ",$s->register($x,"l$x")),"\n";' > $T/l; L1=($(sed -n 1p $T/l)); L2=($(sed -n 2p $T/l)); adm trust ${L1[0]} >/dev/null; adm trust ${L2[0]} >/dev/null
sub ${L1[1]} 17 900 >/dev/null; sub ${L1[1]} 18 100 >/dev/null; sub ${L2[1]} 18 700 >/dev/null; sub ${L2[1]} 19 300 >/dev/null
is 'move to itself' "$(adm move-player ${L1[0]} ${L1[0]})" 'no such players'
is 'move from nobody' "$(adm move-player 9999 ${L2[0]})" 'no such players'
is 'move player' "$(adm move-player ${L1[0]} ${L2[0]})" "player ${L2[0]} is Lost now, with the scores of player ${L1[0]}"
is 'moved scores, the better of both' "$(for b in 17 18 19; do api -G -d do=top -d board=$b | grep Lost | cut -f2-4 | tr '\t' ' '; done | tr '\n' ';')" "${L2[0]} 900 Lost;${L2[0]} 700 Lost;${L2[0]} 300 Lost;"
is 'new key works, old one does not' "$(sub ${L2[1]} 17 950 | line 1) $(sub ${L1[1]} 17 999)" 'ok error unknown player'
is 'same name again' "$(api -H "X-E4-Key: ${L2[1]}" -d do=rename -d name=Lost)" ok
is 'weekly reset' "$(docker exec $N php -r 'require "lib/store.php"; $c=require "config.php"; $c["database"]=":memory:"; $f="/tmp/w.sqlite"; $c["database"]=$f; $s=new Store($c, 1798329599); [$i,$t]=$s->register("Weekly","x"); $s->setTrusted($i,true); $x="1:i:5,2:d:4072c00000000000,3:i:1"; $s->submit($t,1,5,$x); $s->submit($t,8,5,$x); $n=new Store($c, 1798329600+86400*7); echo $s->total(1),$n->total(1),$n->total(8);')" 101
is 'keys not stored' "$(docker exec $N sh -c "cat data/scores.sqlite* | grep -c $A")" 0
is 'parallel writes' "$(docker exec $N php -r 'require "lib/store.php"; $c=require "config.php"; $c["registrations_per_hour"]=99; $s=new Store($c); for($i=0;$i<8;$i++){echo $s->register("Par$i","p$i")[1],"\n";}' > $T/k; for k in $(cat $T/k); do sub $k 12 7 & done | grep -c ok)" 8
docker exec $N php -r 'require "lib/store.php"; $c=require "config.php"; $c["registrations_per_hour"]=99; $s=new Store($c); foreach(["Ann","Ben","Cat"] as $n) echo $s->register($n,"z$n")[1],"\n";' > $T/m; M=($(cat $T/m))
g() { api -H "X-E4-Key: ${M[0]}" -d do=host -d game=$1 -d secret=$(printf 'ab%.0s' {1..16}) -d slots=$2 -d private=$3 --data-urlencode "settings=$4"; }
is 'game bad id' "$(g xyz 2 0 '')" 'error bad game'
is 'game bad slots' "$(g 0000000000000001 99 0 '')" 'error bad slots'
is 'game bad settings' "$(g 0000000000000001 2 0 'a;b')" 'error bad settings'
is 'game private is unlisted' "$(g 0000000000000001 2 1 '' >/dev/null; api -H "X-E4-Key: ${M[1]}" -d do=find)" ok
is 'game private by id' "$(api -H "X-E4-Key: ${M[1]}" -d do=find -d game=0000000000000001 | wc -l)" 2
is 'game id taken' "$(api -H "X-E4-Key: ${M[1]}" -d do=host -d game=0000000000000001 -d secret=$(printf 'ab%.0s' {1..16}) -d slots=2)" 'error game exists'
is 'game closed' "$(api -H "X-E4-Key: ${M[0]}" -d do=update -d game=0000000000000001 -d open=0 >/dev/null; api -H "X-E4-Key: ${M[1]}" -d do=join -d game=0000000000000001)" 'error game closed'
is 'only the host updates' "$(api -H "X-E4-Key: ${M[1]}" -d do=update -d game=0000000000000001 -d open=1)" 'error no such game'
is 'find needs a key' "$(api -d do=find)" 'error unknown player'
docker exec -d $N sh -c 'php relay.php 2>/tmp/relay.log'; sleep .5
docker exec $N php test-relay.php http://127.0.0.1 ${M[@]} || bad=1
is 'relay had no errors' "$(docker exec $N cat /tmp/relay.log | grep -vc '^relay on UDP')" 0
is 'relay memory' "$(docker exec $N sh -c 'for p in /proc/[0-9]*; do grep -qa relay.php $p/cmdline 2>/dev/null && grep -q ^Name:.php $p/status && awk "/VmRSS/{print (\$2<65536)}" $p/status; done' | head -1)" 1
docker exec $N php relay.php unit > $T/unit; is 'unit file' "$(grep -cE '^(ExecStart=/usr/local/bin/php /var/www/html/relay.php|User=www-data|ReadWritePaths=/var/www/html/data)$' $T/unit)" 3; [ -n "$E4_UNIT" ] && cp $T/unit $E4_UNIT
is 'relay by web' "$(curl -s -o /dev/null -w '%{http_code}' $U/relay.php)" 403
[ -n "$E4_SHOT" ] && $E4_SHOT $U $N
docker logs $N 2>&1 | grep -E 'PHP (Warning|Fatal|Notice|Deprecated)|e4:' | head; exit $bad
