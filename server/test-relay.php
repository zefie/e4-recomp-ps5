<?php
// Used by test.sh, inside its container: talks to relay.php as several players.
[$_, $url, $a, $b, $c] = $argv; $bad = 0;
function api($do, $key, $more = []) { global $url;
    return trim(file_get_contents("$url/api.php", false, stream_context_create(['http' => ['method' => 'POST', 'ignore_errors' => true,
        'header' => "X-E4-Key: $key\r\nContent-Type: application/x-www-form-urlencoded", 'content' => http_build_query(['do' => $do] + $more)]]))); }
function is($what, $got, $want) { global $bad; $ok = $got === $want; $bad |= !$ok;
    echo $ok ? "ok   relay: $what\n" : "FAIL relay: $what: got [" . json_encode($got) . '] want [' . json_encode($want) . "]\n"; }
class P { public $id, $secret, $s, $n;
    function __construct($key) { [$this->id, $this->secret] = explode("\t", explode("\n", api('relay', $key))[1]);
        $this->id = (int)$this->id; $this->secret = hex2bin($this->secret); $this->n = (int)(microtime(true) * 1e6); $this->s = stream_socket_client('udp://127.0.0.1:3074'); }
    function make($to, $data, $n = null, $secret = null) { $p = 'E4R1' . pack('NNJ', $this->id, $to, $n ?? ++$this->n) . $data; return $p . substr(hash_hmac('sha256', $p, $secret ?? $this->secret, true), 0, 16); }
    function raw($p) { fwrite($this->s, $p); }
    function send($to, $data) { $this->raw($this->make($to, $data)); }
    function get($wait = .3) { $r = [$this->s]; $n = null; if (!stream_select($r, $n, $n, 0, (int)($wait * 1e6))) return null; $p = fread($this->s, 2048);
        if (!hash_equals(substr(hash_hmac('sha256', substr($p, 0, -16), $this->secret, true), 0, 16), substr($p, -16))) return 'BAD MAC';
        $h = unpack('Nfrom/Nto', $p, 4); return $h['from'] . ':' . substr($p, 20, -16); } }
$game = '00112233445566aa'; $secret = str_repeat('ab', 16);
$A = new P($a); $B = new P($b); $C = new P($c);
$A->send(0, 'hello'); is('echo', $A->get(), '0:hello');
$B->send(0, 'x'); $B->get(); $C->send(0, 'x'); $C->get();
$A->send($B->id, 'early'); is('strangers cannot talk', $B->get(), null);
is('host', api('host', $a, ['game' => $game, 'secret' => $secret, 'slots' => 2, 'settings' => '32769:i:3', 'about' => 'beef']), 'ok');
is('find', substr_count(api('find', $b), "\n"), 1); is('join', api('join', $b, ['game' => $game]), "ok\n{$A->id}");
is('full', api('join', $c, ['game' => $game]), 'error game full'); is('full games are not listed', api('find', $c), 'ok');
usleep(1100000); $A->send($B->id, "one\0two"); is('same game', $B->get(), "{$A->id}:one\0two"); $B->send($A->id, 'back'); is('and back', $A->get(), "{$B->id}:back");
$C->send($A->id, 'intruder'); is('outsider', $A->get(), null);
$p = $A->make($B->id, 'once'); $A->raw($p); is('first copy', $B->get(), "{$A->id}:once"); $A->raw($p); is('replay', $B->get(), null);
$n = $A->n; $A->n += 5; $A->send($B->id, 'newer'); $B->get(); $A->raw($A->make($B->id, 'late', $n + 2)); is('late but new', $B->get(), "{$A->id}:late");
$A->raw($A->make($B->id, 'forged', null, $C->secret)); is('forged', $B->get(), null);
$C->raw(substr_replace($C->make($B->id, 'as A'), pack('N', $A->id), 4, 4)); is('false sender', $B->get(), null);
$A->raw($A->make($B->id, str_repeat('y', 1301))); is('too long', $B->get(), null);
$A->send($B->id, str_repeat('z', 1300)); is('longest', strlen((string)$B->get()), 1300 + strlen("{$A->id}:"));
foreach (['', 'E4R1', random_bytes(60), str_repeat("\xff", 1400)] as $junk) $C->raw($junk); $A->send(0, 'alive'); is('junk', $A->get(), '0:alive');
sleep(1); $t = microtime(true); for ($i = 0; $i < 60; ++$i) { $A->send($B->id, "$i"); $B->get(); } $ms = (microtime(true) - $t) * 1000 / 60; is('under 2 ms each', $ms < 2, true); printf("     %.2f ms a packet\n", $ms);
sleep(1); for ($i = 0; $i < 600; ++$i) $A->send($B->id, "$i"); for ($got = 0; $B->get(.2) !== null; ++$got); is('flood is cut', $got > 100 && $got <= 480, true);
sleep(1); is('host leaves', api('leave', $a), 'ok'); is('game is gone', api('join', $c, ['game' => $game]), 'error no such game'); sleep(10); $A->send($B->id, 'after'); is('no more talking', $B->get(), null);
$A2 = new P($a); sleep(1); $A2->send(0, 'new secret'); is('new secret', $A2->get(), '0:new secret'); $A->send(0, 'old'); is('old secret', $A->get(), null);
for ($i = 0; $i < 20000; ++$i) $C->raw('E4R1' . pack('NNJ', 100000 + $i, 0, 1) . str_repeat('m', 16)); usleep(500000);
$B2 = new P($b); $B2->send(0, 'still here'); is('made-up players keep nobody out', $B2->get(1), '0:still here');
exit($bad);
