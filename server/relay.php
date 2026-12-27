<?php
// Passes the live packets between players of the same game. Runs all the time, under systemd:
//   php relay.php unit | sudo tee /etc/systemd/system/e4-relay.service
//   sudo systemctl daemon-reload && sudo systemctl enable --now e4-relay
//
// Packet, big endian: "E4R1", from (4), to (4), counter (8), payload (up to 1300), then the first 16 bytes of
// HMAC-SHA256 over all before it, with the sender's secret on the way in and the receiver's on the way out.
// A packet to player 0 is answered with the same payload: it opens the player's router and measures the delay.
declare(strict_types=1);
if (PHP_SAPI !== 'cli') {
    http_response_code(403);
    exit;
}
require __DIR__ . '/lib/store.php';
require __DIR__ . '/lib/games.php';
$config = require __DIR__ . '/config.php';

if (($argv[1] ?? '') === 'unit') {
    $data = dirname($config['database']);
    $owner = function_exists('posix_getpwuid') && is_dir($data) ? posix_getpwuid(fileowner($data))['name'] ?? '' : '';
    $user = $owner !== '' && $owner !== 'root' ? $owner : 'www-data';
    echo "[Unit]
Description=Every Extend Extra Extreme relay
After=network-online.target
Wants=network-online.target

[Service]
ExecStart=" . PHP_BINARY . ' ' . __DIR__ . "/relay.php
User=$user
Restart=always
RestartSec=3
NoNewPrivileges=yes
ProtectSystem=strict
ProtectHome=read-only
ReadWritePaths=$data
PrivateTmp=yes
PrivateDevices=yes
ProtectKernelTunables=yes
ProtectKernelModules=yes
ProtectControlGroups=yes
RestrictAddressFamilies=AF_INET AF_INET6 AF_UNIX
CapabilityBoundingSet=
MemoryMax=128M

[Install]
WantedBy=multi-user.target
";
    exit;
}

const HEAD = 20, MAC = 16, MAX = 1300;
const PACKETS = 240, BYTES = 131072;   // each second, for one player

$store = new Store($config);
new Games($store, $config);   // makes the tables
$listen = $config['relay_listen'] ?? '0.0.0.0';
$socket = stream_socket_server("udp://$listen:{$config['relay_port']}", $code, $message, STREAM_SERVER_BIND);
if (!$socket) {
    fwrite(STDERR, "cannot listen on UDP {$config['relay_port']}: $message\n");
    exit(1);
}
stream_set_blocking($socket, false);
fwrite(STDERR, "relay on UDP $listen:{$config['relay_port']}\n");

$players = [];   // id => secret, address, top, seen (bits), out, checked, active, packets, bytes, second
$pairs = [];     // "a:b" => [allowed, checked]
$cleaned = time();
$running = true;
if (function_exists('pcntl_async_signals')) {
    pcntl_async_signals(true);
    $stop = function () use (&$running) { $running = false; };
    pcntl_signal(SIGTERM, $stop);
    pcntl_signal(SIGINT, $stop);
}

/** The player's record with a fresh enough secret, or null. Made-up numbers cost a look in the database, no memory. */
$player = function (int $id, int $now, bool $again = false) use (&$players, $store): ?array {
    $known = $players[$id] ?? null;
    if (!$known || $known['checked'] + 10 <= $now || ($again && $known['checked'] < $now)) {
        $secret = Games::secret($store, $id, $now);
        if ($secret === null) {
            unset($players[$id]);
            return null;
        }
        if (!$known || $known['secret'] !== $secret) {
            $known = ['secret' => $secret, 'address' => '', 'top' => 0, 'seen' => 0, 'out' => (int)(microtime(true) * 1e6),
                'active' => $now, 'packets' => 0, 'bytes' => 0, 'second' => 0];
        }
        $known['checked'] = $now;
        $players[$id] = $known;
    }
    return $known;
};

$send = function (int $from, int $to, string $payload) use (&$players, $socket): void {
    $receiver = &$players[$to];
    $packet = 'E4R1' . pack('NNJ', $from, $to, ++$receiver['out']) . $payload;
    @stream_socket_sendto($socket, $packet . substr(hash_hmac('sha256', $packet, $receiver['secret'], true), 0, MAC),
        0, $receiver['address']);
};

$handle = function (string $packet, string $address) use (&$players, &$pairs, $player, $send, $store): void {
    $size = strlen($packet);
    if ($size < HEAD + MAC || $size > HEAD + MAX + MAC || strncmp($packet, 'E4R1', 4) !== 0) {
        return;
    }
    ['from' => $from, 'to' => $to, 'counter' => $counter] = unpack('Nfrom/Nto/Jcounter', $packet, 4);
    $now = time();
    $good = function (?array $p) use ($packet, $size): bool {
        return $p && hash_equals(substr(hash_hmac('sha256', substr($packet, 0, $size - MAC), $p['secret'], true), 0, MAC),
            substr($packet, $size - MAC));
    };
    if (!$good($player($from, $now)) && !$good($player($from, $now, true))) {   // it may have a new secret
        return;
    }
    $p = &$players[$from];
    // Each counter value counts once, and may come up to 62 packets late.
    if ($counter <= 0) {
        return;
    }
    $ahead = $counter - $p['top'];
    if ($ahead > 0) {
        $p['seen'] = $ahead > 62 ? 1 : (($p['seen'] << $ahead) & 0x7FFFFFFFFFFFFFFF) | 1;
        $p['top'] = $counter;
        $p['address'] = $address;
    } elseif ($ahead < -62 || ($p['seen'] >> -$ahead) & 1) {
        return;
    } else {
        $p['seen'] |= 1 << -$ahead;
    }
    $p['active'] = $now;
    if ($p['second'] !== $now) {
        $p['second'] = $now;
        $p['packets'] = $p['bytes'] = 0;
    }
    $p['bytes'] += $size;
    if (++$p['packets'] > PACKETS || $p['bytes'] > BYTES) {
        return;
    }
    $payload = substr($packet, HEAD, $size - HEAD - MAC);
    if ($to === 0) {
        $send(0, $from, $payload);
        return;
    }
    if ($to === $from || ($players[$to]['address'] ?? '') === '' || !$player($to, $now) || $players[$to]['address'] === '' || !isset($players[$from])) {
        return;
    }
    $pair = min($from, $to) . ':' . max($from, $to);
    $age = $now - ($pairs[$pair][1] ?? 0);
    if ($age >= 10 || (!$pairs[$pair][0] && $age >= 1)) {
        $pairs[$pair] = [Games::together($store, $from, $to, $now), $now];
    }
    if ($pairs[$pair][0]) {
        $send($from, $to, $payload);
    }
};

while ($running) {
    $read = [$socket];
    $none = null;
    if (@stream_select($read, $none, $none, 5)) {
        for ($i = 0; $i < 256; ++$i) {
            $packet = @stream_socket_recvfrom($socket, 2048, 0, $address);
            if ($packet === false || $packet === '' || !$address) {
                break;
            }
            try {
                $handle($packet, $address);
            } catch (PDOException $e) {
                fwrite(STDERR, 'database: ' . $e->getMessage() . "\n");
            }
        }
    }
    if (time() - $cleaned >= 30) {
        $cleaned = time();
        $players = array_filter($players, function ($p) use ($cleaned) {
            return $cleaned - $p['active'] < 300;
        });
        $pairs = array_filter($pairs, function ($p) use ($cleaned) { return $cleaned - $p[1] < 30; });
    }
}
fwrite(STDERR, "relay stopped\n");
