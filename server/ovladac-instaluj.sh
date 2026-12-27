#!/bin/bash
# Instalace ovladače serveru pro Clauda (spouští root, dá se pustit znovu):
#   (forclaude je soukromé: až po hlidac-instaluj.sh, který uloží klíč) curl -fsSL -H @/etc/hra-hlidac/github-hlavicka https://raw.githubusercontent.com/grrrrshadow/forclaude/claude/github-connection-check-m6m898/server/ovladac-instaluj.sh | bash
# Co udělá: HTTPS na portu 443 (Caddy, certifikát Let's Encrypt pro 188-40-178-5.sslip.io),
# za ním ovladač server/hra-ovladac (heslo, běží jako ottd), a zapne API hry na 127.0.0.1:3990.
# Na konci vypíše heslo: vlož ho do formuláře, který ti Claude ukáže (ne do chatu).
set -euo pipefail
[ "$(id -u)" = 0 ] || { echo "Spusť to jako root."; exit 1; }
VETEV=https://raw.githubusercontent.com/grrrrshadow/forclaude/claude/github-connection-check-m6m898/server
DOMENA=188-40-178-5.sslip.io
export DEBIAN_FRONTEND=noninteractive

echo "== programy (caddy)"
apt-get -o DPkg::Lock::Timeout=300 update -qq
apt-get -o DPkg::Lock::Timeout=300 install -y -qq --no-install-recommends caddy python3 sudo openssl >/dev/null

echo "== ovladač"
T=$(mktemp); curl -fsSL -H @/etc/hra-hlidac/github-hlavicka "$VETEV/hra-ovladac" -o "$T"
head -1 "$T" | grep -q '^#!/usr/bin/env python3' && python3 -m py_compile "$T" || { echo "CHYBA: stažený ovladač je poškozený."; exit 1; }
install -m 755 "$T" /usr/local/sbin/hra-ovladac; rm -f "$T"

echo "== heslo"
install -d -o root -g ottd -m 750 /etc/hra-ovladac
[ -s /etc/hra-ovladac/heslo ] || { umask 077; openssl rand -hex 32 > /etc/hra-ovladac/heslo; }
chown ottd:ottd /etc/hra-ovladac/heslo; chmod 600 /etc/hra-ovladac/heslo

echo "== práva: ottd smí jen restartovat server hry a číst deník"
printf 'ottd ALL=(root) NOPASSWD: /usr/bin/systemctl restart ottd\n' > /etc/sudoers.d/hra-ovladac
chmod 440 /etc/sudoers.d/hra-ovladac; visudo -cqf /etc/sudoers.d/hra-ovladac
usermod -aG systemd-journal ottd
install -d -o ottd -g ottd /srv/ottd/data/baseset /srv/ottd/data/baseset/decouple /srv/ottd/odlozene

cat > /etc/systemd/system/hra-ovladac.service <<'U'
[Unit]
Description=Ovladac serveru hry (pro Clauda, 127.0.0.1:8770)
After=network-online.target

[Service]
User=ottd
Group=ottd
SupplementaryGroups=systemd-journal
Environment=HOME=/srv/ottd
ExecStart=/usr/local/sbin/hra-ovladac
Restart=always
RestartSec=3

[Install]
WantedBy=multi-user.target
U

echo "== API hry na 127.0.0.1:3990"
install -d /etc/systemd/system/ottd.service.d
printf '[Service]\nEnvironment=OTTD_AGENT_API=3990\n' > /etc/systemd/system/ottd.service.d/api.conf

echo "== HTTPS (Caddy)"
cat > /etc/caddy/Caddyfile <<C
$DOMENA {
	reverse_proxy 127.0.0.1:8770
}
C
ufw allow 80/tcp >/dev/null; ufw allow 443/tcp >/dev/null

systemctl daemon-reload
systemctl enable -q --now hra-ovladac; systemctl restart hra-ovladac
systemctl enable -q caddy; systemctl restart caddy
# Po restartu server pokračuje v nejnovější uložené hře, ale nikdy v nouzové crash*.sav: ta vzniká při pádu
# a server by na ní padal znovu, nebo by na ní padali hráči při připojení (26. 12.: load z admin okna).
if [ -f /usr/local/sbin/hra-start ] && ! grep -q "crash\*" /usr/local/sbin/hra-start; then
	sed -i "s/-name '\*\.sav'/-name '*.sav' ! -name 'crash*'/" /usr/local/sbin/hra-start
	grep -q "crash\*" /usr/local/sbin/hra-start && echo "== hra-start: crash*.sav se po restartu nenačítá" || echo "POZOR: hra-start jsem neupravil, pošli Claudovi jeho obsah"
fi
echo "== restart serveru hry (zapne API)"; systemctl restart ottd
sleep 5
systemctl is-active --quiet hra-ovladac && systemctl is-active --quiet caddy && echo "HOTOVO: ovladač běží na https://$DOMENA" || { echo "CHYBA:"; journalctl -u hra-ovladac -u caddy -n 20 --no-pager; exit 1; }
echo
echo "Heslo pro Clauda (zkopíruj ho do formuláře, ne do chatu):"
cat /etc/hra-ovladac/heslo
