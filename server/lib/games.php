<?php
declare(strict_types=1);

/** Open games and who is in them. The relay passes packets only between players of the same game. */
final class Games
{
    private const COLUMNS = '/^(\d{1,10}:(i:-?\d{1,19}|d:[0-9a-f]{16})(,(?=\d)|$)){0,64}$/D';
    private Store $store;
    private array $config;
    private int $now;

    public function __construct(Store $store, array $config, ?int $now = null)
    {
        $this->store = $store;
        $this->config = $config;
        $this->now = $now ?? time();
        $store->execute('
            CREATE TABLE IF NOT EXISTS games (
                id TEXT PRIMARY KEY, host INTEGER NOT NULL UNIQUE REFERENCES players(id) ON DELETE CASCADE,
                secret TEXT NOT NULL, slots INTEGER NOT NULL, private INTEGER NOT NULL, open INTEGER NOT NULL,
                settings TEXT NOT NULL, about TEXT NOT NULL, seen INTEGER NOT NULL) WITHOUT ROWID;
            CREATE TABLE IF NOT EXISTS seats (
                player INTEGER PRIMARY KEY REFERENCES players(id) ON DELETE CASCADE,
                game TEXT NOT NULL REFERENCES games(id) ON DELETE CASCADE);
            CREATE INDEX IF NOT EXISTS seats_game ON seats (game);
            CREATE TABLE IF NOT EXISTS relay (
                player INTEGER PRIMARY KEY REFERENCES players(id) ON DELETE CASCADE,
                secret TEXT NOT NULL, until INTEGER NOT NULL);');
    }

    /** What a console needs to use the relay: [player id, secret, address, port]. A new secret each time. */
    public function relay(string $token): array
    {
        $player = $this->player($token, 'relay', 20);
        if (($this->config['relay_address'] ?? '') === '') {
            throw new Fail('no relay', 503);
        }
        $secret = bin2hex(random_bytes(32));
        $this->store->run('INSERT INTO relay VALUES (?, ?, ?) ON CONFLICT (player) DO UPDATE SET
            secret = excluded.secret, until = excluded.until', [$player, $secret, $this->now + 86400]);
        return [$player, $secret, $this->config['relay_address'], (int)$this->config['relay_port']];
    }

    /** Opens a game, and closes one this player still had. */
    public function host(string $token, string $id, string $secret, int $slots, bool $private, string $settings, string $about): void
    {
        $player = $this->player($token, 'host', 20);
        $this->check($id, $secret, $settings, $about);
        if ($slots < 2 || $slots > 16) {
            throw new Fail('bad slots', 422);
        }
        $this->store->atomically(function () use ($player, $id, $secret, $slots, $private, $settings, $about) {
            $this->drop($player);
            if ($this->store->run('SELECT 1 FROM games WHERE id = ?', [$id])->fetch()) {
                throw new Fail('game exists', 409);
            }
            $this->store->run('INSERT INTO games VALUES (?, ?, ?, ?, ?, 1, ?, ?, ?)',
                [$id, $player, $secret, $slots, (int)$private, $settings, $about, $this->now]);
            $this->store->run('INSERT INTO seats VALUES (?, ?)', [$player, $id]);
        });
    }

    /** The host's changes. Also its sign of life: a game not heard of for 90 seconds is gone. */
    public function update(string $token, string $id, bool $open, string $settings, string $about): void
    {
        $player = $this->player($token, 'update', 120);
        $this->check($id, str_repeat('0', 32), $settings, $about);
        if ($this->store->run('UPDATE games SET open = ?, settings = ?, about = ?, seen = ? WHERE id = ? AND host = ? AND seen > ?',
            [(int)$open, $settings, $about, $this->now, $id, $player, $this->now - 90])->rowCount() === 0) {
            throw new Fail('no such game', 404);
        }
    }

    /** Takes a seat. Returns the host's player id. */
    public function join(string $token, string $id): int
    {
        $player = $this->player($token, 'join', 30);
        return $this->store->atomically(function () use ($player, $id) {
            $game = $this->store->run('SELECT * FROM games WHERE id = ? AND seen > ?', [$id, $this->now - 90])->fetch();
            if (!$game) {
                throw new Fail('no such game', 404);
            }
            if ($this->store->run('SELECT 1 FROM seats WHERE player = ? AND game = ?', [$player, $id])->fetch()) {
                return (int)$game['host'];
            }
            if (!$game['open']) {
                throw new Fail('game closed', 409);
            }
            if ((int)$this->store->run('SELECT COUNT(*) FROM seats WHERE game = ?', [$id])->fetchColumn() >= $game['slots']) {
                throw new Fail('game full', 409);
            }
            $this->drop($player);
            $this->store->run('INSERT INTO seats VALUES (?, ?)', [$player, $id]);
            return (int)$game['host'];
        });
    }

    /** Leaves the game this player is in. When the host leaves, the game is over. */
    public function leave(string $token): void
    {
        $player = $this->player($token, 'leave', 60);
        $this->store->atomically(function () use ($player) { $this->drop($player); });
    }

    /** Open public games with a free seat, or the one with this id, private or not. */
    public function find(string $token, string $id, int $count): array
    {
        $this->player($token, 'find', 60);
        $this->store->run('DELETE FROM games WHERE seen <= ?', [$this->now - 90]);
        $sql = 'SELECT g.id, g.host, p.name, g.secret, g.slots, (SELECT COUNT(*) FROM seats s WHERE s.game = g.id) AS taken,
            g.settings, g.about FROM games g JOIN players p ON p.id = g.host WHERE NOT p.banned AND ';
        return $id !== ''
            ? $this->store->run($sql . 'g.id = ?', [$id])->fetchAll()
            : $this->store->run($sql . 'g.open AND NOT g.private AND taken < g.slots ORDER BY g.seen DESC LIMIT ?',
                [max(1, min(50, $count))])->fetchAll();
    }

    // ---- for relay.php
    /** The secret of a player who may use the relay, or null. */
    public static function secret(Store $store, int $player, int $now): ?string
    {
        $row = $store->run('SELECT r.secret FROM relay r JOIN players p ON p.id = r.player
            WHERE r.player = ? AND r.until > ? AND NOT p.banned', [$player, $now])->fetch();
        return $row ? hex2bin($row['secret']) : null;
    }

    public static function together(Store $store, int $a, int $b, int $now): bool
    {
        return (bool)$store->run('SELECT 1 FROM seats x JOIN seats y ON y.game = x.game JOIN games g ON g.id = x.game
            WHERE x.player = ? AND y.player = ? AND g.seen > ?', [$a, $b, $now - 90])->fetch();
    }

    // ---- helpers
    private function drop(int $player): void
    {
        $this->store->run('DELETE FROM games WHERE host = ?', [$player]);
        $this->store->run('DELETE FROM seats WHERE player = ?', [$player]);
    }

    private function player(string $token, string $what, int $most): int
    {
        $id = (int)$this->store->player($token)['id'];
        $this->store->limit($what, (string)$id, $most, 60);
        return $id;
    }

    private function check(string $id, string $secret, string $settings, string $about): void
    {
        if (!preg_match('/^[0-9a-f]{16}$/D', $id) || !preg_match('/^[0-9a-f]{32}$/D', $secret)) {
            throw new Fail('bad game', 422);
        }
        if (strlen($settings) > 2048 || !preg_match(self::COLUMNS, $settings)) {
            throw new Fail('bad settings', 422);
        }
        if (strlen($about) > 1024 || !preg_match('/^([0-9a-f]{2})*$/D', $about)) {
            throw new Fail('bad about', 422);
        }
    }
}
