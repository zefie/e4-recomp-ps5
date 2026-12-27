<?php
// Every Extend Extra Extreme leaderboards: settings. Do not change them here: put your own into config.local.php,
// which wins over this file and which git ignores. See config.local.example.php.
$config = [
    // SQLite file. Best kept outside the web folder, e.g. '/var/lib/e4/scores.sqlite'.
    'database' => __DIR__ . '/data/scores.sqlite',
    // Boards the game uses: 3 to 21 and 31 (all time), and their weekly partners.
    'boards' => range(1, 32),
    'weekly' => array_merge([1, 2], range(22, 30), [32]),   // reset on Monday 00:00 UTC
    // The game's own twelve boards, in its order: group, name, all time number, weekly number.
    'titles' => [
        ['E4 Unlimited', 'Stage 1', 8, 1],
        ['E4 Unlimited', 'Stage 2', 9, 2],
        ['E4 Unlimited', 'Stage 3', 10, 22],
        ['E4 Unlimited', 'Stage 4', 11, 23],
        ['E4 Time Limited', 'Stage 1, 5 minutes', 16, 24],
        ['E4 Time Limited', 'Stage 2, 10 minutes', 17, 25],
        ['E4 Time Limited', 'Stage 3, 15 minutes', 18, 26],
        ['E4 Time Limited', 'Stage 4, 20 minutes', 19, 27],
        ['More', 'E4 Play Rating', 14, 30],
        ['More', 'R4, The Revenge', 15, 28],
        ['More', 'H4, Versus Live', 20, 29],
        ['More', 'S4, Wiz Ur Muzik', 31, 32],
    ],
    // Highest main score a board accepts; 0 is no limit. Add entries as real scores show what is possible.
    'max_rating' => ['default' => 0],
    // Scores that wait for `php admin.php approve`. Nobody knows yet what the best players reach, so these only
    // catch the absurd. An ordinary run has about 2 billion points a second. Tighten them as real scores come in.
    'review_points_per_second' => 100000000000000,
    'review_times_best' => 1000,       // this many times the best on the board,
    'review_min_players' => 20,        // once this many players are on it
    'registrations_per_hour' => 5,     // for one address
    'submits_per_minute' => 20,        // for one player
    'reads_per_minute' => 240,         // for one address
    // Multiplayer relay (relay.php). Open this UDP port in the firewall. '' as the address turns multiplayer off.
    'relay_address' => '',
    'relay_port' => 3074,
    'relay_listen' => '0.0.0.0',
];
return is_file(__DIR__ . '/config.local.php') ? array_replace($config, require __DIR__ . '/config.local.php') : $config;
