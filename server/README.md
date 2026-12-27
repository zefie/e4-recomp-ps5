# Server for leaderboards and versus

Three parts, all in this folder:

- `api.php`: takes scores, gives rankings, and keeps the list of open versus games
- `index.php`: a web page that shows the leaderboards
- `relay.php`: a small program that passes versus packets between players, so nobody has to open a port at home

Without the relay the leaderboards still work, and versus is off.

## What you need

- A web server with **HTTPS** and a certificate that browsers accept, such as one from Let's Encrypt. The game takes
  nothing else, and does not follow redirects.
- **PHP 7.4 or newer** with SQLite: `sudo apt install php-sqlite3 php-cli` on Debian and Ubuntu.
- For versus, systemd and one **UDP port** open to the internet, 3074 unless you change it.

## Leaderboards

1. Copy this folder to your web space, for example as `e4/`, with its hidden `.htaccess` files.
2. Copy `config.local.example.php` to `config.local.php`. Put your server's name in `relay_address`, or make it `''` for
   leaderboards only. All other settings are in `config.php`, and those you repeat in the local file win.
3. Let PHP write to `data/`: `sudo chown www-data data` (or whichever user runs PHP).
4. Open `https://your.server/e4/api.php?do=top&board=8`. It should say `ok` and then `0`.

If it does not:

| It says | Do this |
|---|---|
| `PHP has no pdo_sqlite` | install `php-sqlite3` and restart the web server, or PHP-FPM |
| `PHP cannot write to the data folder` | step 3 |
| `error server` | look for a line with `e4:` in the web server's error log |

**Check that these are refused**: `config.php`, `config.local.php`, `admin.php`, `lib/store.php` and `data/`. Apache does
that with the `.htaccess` files, when `AllowOverride` lets them. nginx ignores them, so give it this:

```nginx
location ~ ^/e4/(data|lib)/ { deny all; }
location ~ ^/e4/((config.*|admin|relay|test-relay)\.php|README\.md|test\.sh)$ { deny all; }
```

Put them before the block that runs PHP. The database holds the players' keys, so on nginx move it out of the web folder
as well, with `database` in `config.local.php`.

Behind a proxy or a CDN every player seems to have the proxy's address, and the limits for one address then hit all of
them. Have the web server restore the real one, as `mod_remoteip` does.

## Relay

From this folder on the server:

```sh
php relay.php unit | sudo tee /etc/systemd/system/e4-relay.service
sudo systemctl daemon-reload
sudo systemctl enable --now e4-relay
systemctl status e4-relay
```

It should be `active (running)`. Then open the port, for example `sudo ufw allow 3074/udp`, or with firewalld
`sudo firewall-cmd --permanent --add-port=3074/udp && sudo firewall-cmd --reload`. A hosting provider may have another
firewall in its control panel.

Restart it after changing the settings or updating the files: `sudo systemctl restart e4-relay`.

## The game

In the main folder, copy `.env.example` to `.env` and fill it in, then build the app as the main README says:

```sh
E4_SERVER_URL="https://your.server/e4/api.php"
E4_SERVER_NAME="My Server"
```

Players who already have an app can switch to your server without a new build, with two lines in `userdata/args.txt`:
`server=https://your.server/e4/api.php` and `server_name=My Server`.

The name is shown where the game used to say Xbox LIVE. At its start the game says whether the leaderboards are on. If
versus says that the server does not answer, the UDP port is most likely closed.

## Looking after it

`php admin.php` on the server, as the user that owns `data/`:

| | |
|---|---|
| `players` | who has registered |
| `held` | scores that wait, because they are far beyond what is likely |
| `approve <player>`, `reject <player>` | decide about them |
| `trust <player>`, `untrust <player>` | their scores never wait |
| `ban <player>`, `unban <player>` | hides them and refuses their scores |
| `delete-score <board> <player>`, `delete-player <player>` | removes them |
| `move-player <old> <new>` | name and scores, for someone who lost their key |

**Backup:** the file in `data/`. `sqlite3 data/scores.sqlite ".backup scores-backup.sqlite"` is safe while it runs.

**To shut it down:** `sudo systemctl disable --now e4-relay`, and remove the folder. The game then plays offline and
keeps unsent scores.

## What to expect

Players have no accounts: each console makes itself a key. Scores come from the player's own console, so a determined
cheater can send a believable one. The server refuses scores that contradict themselves and holds absurd ones, and the
rest is up to `ban` and `delete-score`. Versus traffic is signed but not encrypted. Players do not see each other's
addresses. The database has names, keys and scores, so treat it as personal data.

## Tests

`./test.sh` checks everything in throwaway Docker containers and touches nothing else.
