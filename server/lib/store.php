<?php
declare(strict_types=1);

final class Fail extends RuntimeException {}

/** All storage and rules. Works on PHP 7.4 and later with pdo_sqlite. */
final class Store
{
    /** What the game sends for each board: the type of each column (i integer, d double), then which one is the score. */
    private const TIMED = ['idi', 1];
    private const COLUMNS = [
        1 => self::TIMED, 2 => self::TIMED, 3 => ['iii', 1], 4 => ['iii', 2], 5 => ['iii', 1], 6 => ['iii', 1], 7 => ['iii', 1],
        8 => self::TIMED, 9 => self::TIMED, 10 => self::TIMED, 11 => self::TIMED, 12 => self::TIMED, 13 => ['d', 0],
        14 => ['id', 1], 15 => ['ii', 1], 16 => self::TIMED, 17 => self::TIMED, 18 => self::TIMED, 19 => self::TIMED,
        20 => ['ii', 1], 21 => ['ii', 1], 22 => self::TIMED, 23 => self::TIMED, 24 => self::TIMED, 25 => self::TIMED,
        26 => self::TIMED, 27 => self::TIMED, 28 => ['ii', 1], 29 => ['ii', 2], 30 => ['di', 2],
        31 => ['idiiiiiiiiiiiiiiiiiiii', 1], 32 => ['idiiiiiiiiiiiiiiiiiiii', 1],
    ];
    /** Seconds a run on these boards can last. Column 2 of the timed boards is how long it did. */
    private const LIMITS = [16 => 300, 24 => 300, 17 => 600, 25 => 600, 18 => 900, 26 => 900, 19 => 1200, 27 => 1200];
    private PDO $db;
    private array $config;
    private int $now;

    public function __construct(array $config, ?int $now = null)
    {
        $this->config = $config;
        $this->now = $now ?? time();
        $this->db = new PDO('sqlite:' . $config['database'], null, null, [
            PDO::ATTR_ERRMODE => PDO::ERRMODE_EXCEPTION,
            PDO::ATTR_DEFAULT_FETCH_MODE => PDO::FETCH_ASSOC,
        ]);
        $this->db->exec('PRAGMA busy_timeout = 5000; PRAGMA journal_mode = WAL; PRAGMA foreign_keys = ON');
        $this->db->exec('
            CREATE TABLE IF NOT EXISTS players (
                id INTEGER PRIMARY KEY AUTOINCREMENT, name TEXT NOT NULL COLLATE NOCASE UNIQUE,
                token_hash TEXT NOT NULL UNIQUE, created INTEGER NOT NULL, banned INTEGER NOT NULL DEFAULT 0);
            CREATE TABLE IF NOT EXISTS scores (
                board INTEGER NOT NULL, period INTEGER NOT NULL, player INTEGER NOT NULL
                    REFERENCES players(id) ON DELETE CASCADE,
                rating INTEGER NOT NULL, columns TEXT NOT NULL, achieved INTEGER NOT NULL,
                PRIMARY KEY (board, period, player)) WITHOUT ROWID;
            CREATE INDEX IF NOT EXISTS ranking ON scores (board, period, rating DESC, achieved, player);
            CREATE TABLE IF NOT EXISTS held (
                board INTEGER NOT NULL, period INTEGER NOT NULL, player INTEGER NOT NULL
                    REFERENCES players(id) ON DELETE CASCADE,
                rating INTEGER NOT NULL, columns TEXT NOT NULL, achieved INTEGER NOT NULL, why TEXT NOT NULL,
                PRIMARY KEY (board, period, player)) WITHOUT ROWID;
            CREATE TABLE IF NOT EXISTS trusted (player INTEGER PRIMARY KEY REFERENCES players(id) ON DELETE CASCADE);
            CREATE TABLE IF NOT EXISTS hits (bucket TEXT NOT NULL, at INTEGER NOT NULL);
            CREATE INDEX IF NOT EXISTS hits_bucket ON hits (bucket, at);
            CREATE TABLE IF NOT EXISTS secrets (name TEXT PRIMARY KEY, value TEXT NOT NULL);');
    }

    /** Returns [id, token]. The token is shown once; only its hash is kept. */
    public function register(string $name, string $address): array
    {
        $this->limit('register', $address, (int)$this->config['registrations_per_hour'], 3600);
        $name = $this->checkName($name);
        $token = bin2hex(random_bytes(32));
        try {
            $this->run('INSERT INTO players (name, token_hash, created) VALUES (?, ?, ?)',
                [$name, hash('sha256', $token), $this->now]);
        } catch (PDOException $e) {
            throw $this->nameError($e);
        }
        return [(int)$this->db->lastInsertId(), $token];
    }

    public function rename(string $token, string $name): void
    {
        $player = $this->player($token);
        $this->limit('rename', (string)$player['id'], 10, 3600);
        try {
            $this->run('UPDATE players SET name = ? WHERE id = ?', [$this->checkName($name), $player['id']]);
        } catch (PDOException $e) {
            throw $this->nameError($e);
        }
    }

    /** Keeps the player's best. Sending the same score again changes nothing. Returns the rank, 0 when it is held. */
    public function submit(string $token, int $board, int $rating, string $columns): int
    {
        $player = $this->player($token);
        $this->checkBoard($board);
        $this->limit('submit', (string)$player['id'], (int)$this->config['submits_per_minute'], 60);
        $max = $this->config['max_rating'][$board] ?? $this->config['max_rating']['default'] ?? 0;
        if ($rating < 0 || ($max > 0 && $rating > $max)) {
            throw new Fail('score out of range', 422);
        }
        // id:type:value, at most 64: type i (integer) or d (IEEE double as 16 hex digits)
        if (strlen($columns) > 2048 ||
            !preg_match('/^(\d{1,5}:(i:-?\d{1,19}|d:[0-9a-f]{16})(,(?=\d)|$)){0,64}$/D', $columns)) {
            throw new Fail('bad columns', 422);
        }
        $values = $this->checkColumns($board, $rating, $columns);
        $period = $this->period($board);
        $why = $this->doubt($player, $board, $rating, $values);
        if ($why !== '') {
            $this->run('INSERT INTO held (board, period, player, rating, columns, achieved, why) VALUES (?, ?, ?, ?, ?, ?, ?)
                        ON CONFLICT (board, period, player) DO UPDATE SET rating = excluded.rating,
                        columns = excluded.columns, achieved = excluded.achieved, why = excluded.why
                        WHERE excluded.rating > held.rating',
                [$board, $period, $player['id'], $rating, $columns, $this->now, $why]);
            return 0;
        }
        $this->run('INSERT INTO scores (board, period, player, rating, columns, achieved) VALUES (?, ?, ?, ?, ?, ?)
                    ON CONFLICT (board, period, player) DO UPDATE SET
                    rating = excluded.rating, columns = excluded.columns, achieved = excluded.achieved
                    WHERE excluded.rating > scores.rating',
            [$board, $period, $player['id'], $rating, $columns, $this->now]);
        return $this->rank($board, $period, (int)$player['id']);
    }

    /** Rows from a rank, 1 first. Each has rank, id, name, rating, columns. */
    public function top(int $board, int $from, int $count, string $address): array
    {
        $this->checkBoard($board);
        $this->limit('read', $address, (int)$this->config['reads_per_minute'], 60);
        return $this->rows($board, max(1, $from), $count);
    }

    /** Rows with the player in the middle. Empty when the player has no score on this board. */
    public function around(string $token, int $board, int $count, string $address): array
    {
        $player = $this->player($token);
        $this->checkBoard($board);
        $this->limit('read', $address, (int)$this->config['reads_per_minute'], 60);
        $rank = $this->rank($board, $this->period($board), (int)$player['id']);
        return $rank === 0 ? [] : $this->rows($board, max(1, $rank - intdiv($count, 2)), $count);
    }

    public function total(int $board): int
    {
        return (int)$this->run('SELECT COUNT(*) FROM scores s JOIN players p ON p.id = s.player
            WHERE board = ? AND period = ? AND NOT p.banned', [$board, $this->period($board)])->fetchColumn();
    }

    // ---- moderation (admin.php)
    public function held(): array
    {
        return $this->run('SELECT h.*, p.name FROM held h JOIN players p ON p.id = h.player ORDER BY h.achieved')->fetchAll();
    }

    /** Puts a player's held scores on the boards. */
    public function approve(int $id): int
    {
        return $this->atomically(function () use ($id) {
            $this->run('INSERT INTO scores (board, period, player, rating, columns, achieved)
                        SELECT board, period, player, rating, columns, achieved FROM held WHERE player = ?
                        ON CONFLICT (board, period, player) DO UPDATE SET
                        rating = excluded.rating, columns = excluded.columns, achieved = excluded.achieved
                        WHERE excluded.rating > scores.rating', [$id]);
            return $this->reject($id);
        });
    }

    public function reject(int $id): int
    {
        return $this->run('DELETE FROM held WHERE player = ?', [$id])->rowCount();
    }

    /**
     * For someone who lost their key and is registered a second time: the new player gets the old one's name and
     * scores, the better one where both have a score. The old player is gone then. Returns the name.
     */
    public function movePlayer(int $old, int $new): string
    {
        return $this->atomically(function () use ($old, $new) {
            $from = $this->run('SELECT * FROM players WHERE id = ?', [$old])->fetch();
            $to = $this->run('SELECT * FROM players WHERE id = ?', [$new])->fetch();
            if ($old === $new || !$from || !$to) {
                throw new Fail('no such players', 404);
            }
            if ($from['banned'] || $to['banned']) {
                throw new Fail('banned', 403);
            }
            foreach (['scores' => 'rating, columns, achieved', 'held' => 'rating, columns, achieved, why'] as $table => $fields) {
                $better = implode(', ', array_map(function ($f) { return "$f = excluded.$f"; }, explode(', ', $fields)));
                $this->run("INSERT INTO $table (board, period, player, $fields)
                    SELECT board, period, ?, $fields FROM $table WHERE player = ?
                    ON CONFLICT (board, period, player) DO UPDATE SET $better WHERE excluded.rating > $table.rating", [$new, $old]);
            }
            $this->run('INSERT OR IGNORE INTO trusted SELECT ? FROM trusted WHERE player = ?', [$new, $old]);
            $this->run('DELETE FROM players WHERE id = ?', [$old]);
            $this->run('UPDATE players SET name = ?, created = ? WHERE id = ?', [$from['name'], min($from['created'], $to['created']), $new]);
            return $from['name'];
        });
    }

    /** A trusted player's scores are never held. */
    public function setTrusted(int $id, bool $trusted): bool
    {
        if (!$this->run('SELECT 1 FROM players WHERE id = ?', [$id])->fetch()) {
            return false;
        }
        $this->run($trusted ? 'INSERT OR IGNORE INTO trusted VALUES (?)' : 'DELETE FROM trusted WHERE player = ?', [$id]);
        return true;
    }

    public function players(): array
    {
        return $this->run('SELECT p.id, p.name, p.banned, p.created, COUNT(s.board) AS boards
            FROM players p LEFT JOIN scores s ON s.player = p.id GROUP BY p.id ORDER BY p.id')->fetchAll();
    }

    public function setBanned(int $id, bool $banned): bool
    {
        return $this->run('UPDATE players SET banned = ? WHERE id = ?', [(int)$banned, $id])->rowCount() > 0;
    }

    public function deleteScore(int $board, int $id): int
    {
        return $this->run('DELETE FROM scores WHERE board = ? AND player = ?', [$board, $id])->rowCount();
    }

    public function deletePlayer(int $id): bool
    {
        return $this->run('DELETE FROM players WHERE id = ?', [$id])->rowCount() > 0;
    }

    // ---- helpers
    private function rows(int $board, int $from, int $count): array
    {
        $rows = $this->run('SELECT p.id, p.name, s.rating, s.columns FROM scores s JOIN players p ON p.id = s.player
            WHERE s.board = ? AND s.period = ? AND NOT p.banned
            ORDER BY s.rating DESC, s.achieved, s.player LIMIT ? OFFSET ?',
            [$board, $this->period($board), max(1, min(100, $count)), $from - 1])->fetchAll();
        foreach ($rows as $i => &$row) {
            $row['rank'] = $from + $i;
        }
        return $rows;
    }

    private function rank(int $board, int $period, int $player): int
    {
        $own = $this->run('SELECT s.rating, s.achieved FROM scores s JOIN players p ON p.id = s.player
            WHERE board = ? AND period = ? AND player = ? AND NOT p.banned', [$board, $period, $player])->fetch();
        if (!$own) {
            return 0;
        }
        return 1 + (int)$this->run('SELECT COUNT(*) FROM scores s JOIN players p ON p.id = s.player
            WHERE s.board = ? AND s.period = ? AND NOT p.banned AND (s.rating > ? OR (s.rating = ? AND
            (s.achieved < ? OR (s.achieved = ? AND s.player < ?))))',
            [$board, $period, $own['rating'], $own['rating'], $own['achieved'], $own['achieved'], $player])->fetchColumn();
    }

    /** 0 for all time, else the Monday that starts this week. */
    private function period(int $board): int
    {
        if (!in_array($board, $this->config['weekly'], true)) {
            return 0;
        }
        return (int)gmdate('Ymd', $this->now - ((int)gmdate('N', $this->now) - 1) * 86400);
    }

    public function player(string $token): array
    {
        $row = preg_match('/^[0-9a-f]{64}$/D', $token)
            ? $this->run('SELECT id, banned, created FROM players WHERE token_hash = ?', [hash('sha256', $token)])->fetch() : false;
        if (!$row) {
            throw new Fail('unknown player', 401);
        }
        if ($row['banned']) {
            throw new Fail('banned', 403);
        }
        return $row;
    }

    /** Refuses what the game cannot have sent. Returns the values by column. */
    private function checkColumns(int $board, int $rating, string $columns): array
    {
        [$types, $score] = self::COLUMNS[$board];
        $values = [];
        foreach ($columns === '' ? [] : explode(',', $columns) as $column) {
            [$id, $type, $value] = explode(':', $column);
            $id = (int)$id;
            if ($id < 1 || $id > strlen($types) || $types[$id - 1] !== $type || isset($values[$id])) {
                throw new Fail('columns do not fit the board', 422);
            }
            $values[$id] = $type === 'd' ? unpack('E', hex2bin($value))[1] : filter_var($value, FILTER_VALIDATE_INT);
            if ($values[$id] === false || (is_float($values[$id]) && !is_finite($values[$id]))) {
                throw new Fail('bad columns', 422);
            }
        }
        if ($score > 0 && ($values[$score] ?? null) !== $rating) {
            throw new Fail('columns do not fit the score', 422);
        }
        if ($types === 'idi') {
            $seconds = $values[2] ?? 0.0;
            if ($seconds < 1 || $seconds > (self::LIMITS[$board] ?? 86400) + 1 || ($values[3] ?? -1) < 0) {
                throw new Fail('columns do not fit the board', 422);
            }
        }
        // The play rating is sent twice: as it is, and in millionths
        if ($board === 14 || $board === 30) {
            if (abs(($values[$board === 14 ? 2 : 1] ?? -1.0) * 1e6 - $rating) > 1) {
                throw new Fail('columns do not fit the score', 422);
            }
        }
        return $values;
    }

    /** Why a score should wait for a look, or ''. */
    private function doubt(array $player, int $board, int $rating, array $values): string
    {
        if ($this->run('SELECT 1 FROM trusted WHERE player = ?', [$player['id']])->fetch()) {
            return '';
        }
        $timed = self::COLUMNS[$board][0] === 'idi';
        if ($timed && $values[2] > $this->now - $player['created']) {
            return 'longer than the player has been registered';
        }
        if ($timed && $rating / $values[2] > $this->config['review_points_per_second']) {
            return 'too many points for its time';
        }
        // The best on this board or its weekly or all time partner, in any week
        $boards = [$board];
        foreach ($this->config['titles'] as $title) {
            if ($board === $title[2] || $board === $title[3]) {
                $boards = [$title[2], $title[3]];
            }
        }
        $known = $this->run('SELECT MAX(s.rating) AS best, COUNT(DISTINCT s.player) AS players FROM scores s JOIN players p ON p.id = s.player WHERE NOT p.banned AND s.board IN (' .
            implode(',', array_map('intval', $boards)) . ')')->fetch();
        return $known['players'] >= $this->config['review_min_players'] && $rating > $known['best'] * $this->config['review_times_best']
            ? 'far above the best' : '';
    }

    private function checkBoard(int $board): void
    {
        if (!in_array($board, $this->config['boards'], true)) {
            throw new Fail('unknown board', 404);
        }
    }

    /** An Xbox gamertag has at most 15 characters, and the game's font covers these. */
    private function checkName(string $name): string
    {
        $name = trim(preg_replace('/ {2,}/', ' ', $name) ?? '');
        if (!preg_match('/^[A-Za-z0-9][A-Za-z0-9 _.-]{1,14}$/D', $name)) {
            throw new Fail('name: 2 to 15 letters, digits, spaces, _ . -', 422);
        }
        return $name;
    }

    private function nameError(PDOException $e): Throwable
    {
        return strpos($e->getMessage(), 'players.name') !== false ? new Fail('name taken', 409) : $e;
    }

    /** Addresses are only kept as keyed hashes, and only while they count. */
    public function limit(string $what, string $who, int $most, int $seconds): void
    {
        $key = $this->run("SELECT value FROM secrets WHERE name = 'hash'")->fetchColumn();
        if (!$key) {
            $this->run("INSERT OR IGNORE INTO secrets VALUES ('hash', ?)", [bin2hex(random_bytes(32))]);
            $key = $this->run("SELECT value FROM secrets WHERE name = 'hash'")->fetchColumn();
        }
        $bucket = $what . ':' . substr(hash_hmac('sha256', $who, $key), 0, 32);
        $this->run('DELETE FROM hits WHERE at <= ?', [$this->now - 3600]);
        $count = (int)$this->run('SELECT COUNT(*) FROM hits WHERE bucket = ? AND at > ?', [$bucket, $this->now - $seconds])->fetchColumn();
        if ($count >= $most) {
            throw new Fail('too many requests', 429);
        }
        $this->run('INSERT INTO hits VALUES (?, ?)', [$bucket, $this->now]);
    }

    public function execute(string $sql): void
    {
        $this->db->exec($sql);
    }

    /** All of it or nothing, and alone. */
    public function atomically(callable $work)
    {
        $this->db->exec('BEGIN IMMEDIATE');
        try {
            $result = $work();
            $this->db->exec('COMMIT');
            return $result;
        } catch (Throwable $e) {
            $this->db->exec('ROLLBACK');
            throw $e;
        }
    }

    public function run(string $sql, array $values = []): PDOStatement
    {
        $statement = $this->db->prepare($sql);
        foreach (array_values($values) as $i => $value) {
            $statement->bindValue($i + 1, $value, is_int($value) ? PDO::PARAM_INT : PDO::PARAM_STR);
        }
        $statement->execute();
        return $statement;
    }
}
