#!/bin/bash
# Hlídač serveru hry: jednou nainstalovat na serveru (root), pak server řídí soubor server/rizeni.txt v repu forclaude.
#   bash hlidac-instaluj.sh
# Každých 5 minut si stáhne server/rizeni.txt (jen čte, nic neposílá) a udělá jen to, co umí: přestaví server na
# build hráčů (hra-stahni z vydání server-<číslo>, jinak hra-postav: překlad na serveru), nastaví jméno serveru,
# viditelnost (neveřejný: invite-only) a čas na připojení klienta. Žádné jiné příkazy, žádné klíče, žádná hesla:
# hodnoty ze souboru se přísně kontrolují a cokoli jiného se zahodí. Záznam: journalctl -u hra-hlidac.
set -euo pipefail
[ "$(id -u)" = 0 ] || { echo "Spusť to jako root."; exit 1; }
command -v hra-postav >/dev/null || { echo "Chybí hra-postav: nejdřív instaluj.sh."; exit 1; }

# Samotný hlídač (server/hra-hlidac) se stáhne z repa jen teď, při instalaci; nová verze = spustit tohle znovu.
T=$(mktemp); curl -fsSL --max-time 30 https://raw.githubusercontent.com/grrrrshadow/forclaude/claude/github-connection-check-m6m898/server/hra-hlidac -o "$T"
head -1 "$T" | grep -q '^#!/bin/bash' && bash -n "$T" || { echo "Hlídač se nestáhl."; exit 1; }
install -m 755 "$T" /usr/local/sbin/hra-hlidac; rm -f "$T"

cat > /etc/systemd/system/hra-hlidac.service <<'U'
[Unit]
Description=Hlidac serveru hry (cte server/rizeni.txt)
After=network-online.target
[Service]
Type=oneshot
ExecStart=/usr/local/sbin/hra-hlidac
U
cat > /etc/systemd/system/hra-hlidac.timer <<'U'
[Unit]
Description=Hlidac serveru hry kazdych 5 minut
[Timer]
OnBootSec=2min
OnUnitActiveSec=5min
[Install]
WantedBy=timers.target
U
systemctl daemon-reload
systemctl enable --now hra-hlidac.timer
systemctl start hra-hlidac.service --no-block
echo "Hlídač běží. Záznam: journalctl -u hra-hlidac -f"
