<?php
// Copy this to config.local.php and change it. Anything from config.php can stand here.
return [
    // The name or address players reach the relay at: this server's own. Without it there is no versus.
    'relay_address' => 'games.example.org',
    // 'relay_port' => 3074,
    // Outside the web folder is safer. The web server's user must be able to write to the folder.
    // 'database' => '/var/lib/e4/scores.sqlite',
];
