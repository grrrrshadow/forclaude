#!/bin/bash
# Hlídač serveru hry: jednou nainstalovat na serveru (root), pak server řídí soubor server/rizeni.txt v repu forclaude.
# forclaude je soukromé: server má vlastní klíč jen ke čtení (fine-grained token GitHubu, repo forclaude, Contents: Read).
# Na serveru jako root (klíč se zeptá a nikde se neukáže):
#   read -rsp "Klíč GitHubu: " K; echo; curl -fsSL -H "Authorization: Bearer $K" \
#     https://raw.githubusercontent.com/grrrrshadow/forclaude/claude/github-connection-check-m6m898/server/hlidac-instaluj.sh | HRA_KLIC="$K" bash; unset K
# Každých 5 minut si stáhne server/rizeni.txt (jen čte, nic neposílá) a udělá jen to, co umí: přestaví server na
# build hráčů (hra-stahni z vydání server-<číslo>, jinak hra-postav: překlad na serveru), nastaví jméno serveru,
# viditelnost (neveřejný: invite-only) a čas na připojení klienta. Žádné jiné příkazy; hodnoty ze souboru se přísně
# kontrolují a cokoli jiného se zahodí. Záznam: journalctl -u hra-hlidac.
set -euo pipefail
[ "$(id -u)" = 0 ] || { echo "Spusť to jako root."; exit 1; }
command -v hra-postav >/dev/null || { echo "Chybí hra-postav: nejdřív instaluj.sh."; exit 1; }
REPO=grrrrshadow/forclaude; VETEV=https://raw.githubusercontent.com/$REPO/claude/github-connection-check-m6m898/server
D=/etc/hra-hlidac; KLIC=$D/github-hlavicka

# Klíč: hlavička pro curl (-H @soubor) a pro git; čte root a skupina ottd (hra-postav stahuje jako ottd).
install -d -m 750 -o root -g ottd $D
if [ -n "${HRA_KLIC:-}" ]; then
	[[ $HRA_KLIC =~ ^[A-Za-z0-9_]{20,255}$ ]] || { echo "Klíč nevypadá jako token GitHubu."; exit 1; }
	( umask 027; printf 'Authorization: Bearer %s\n' "$HRA_KLIC" > $KLIC.novy ); chown root:ottd $KLIC.novy; chmod 640 $KLIC.novy; mv $KLIC.novy $KLIC
fi
[ -s $KLIC ] || { echo "Chybí klíč: pusť to s HRA_KLIC (návod nahoře)."; exit 1; }
curl -fsS --max-time 30 -o /dev/null -H @$KLIC "$VETEV/rizeni.txt" || { echo "Klíč nefunguje: forclaude s ním nejde číst."; exit 1; }
echo "klíč funguje"

# Samotný hlídač (server/hra-hlidac) se stáhne z repa jen teď, při instalaci; nová verze = spustit tohle znovu.
T=$(mktemp); curl -fsSL --max-time 30 -H @$KLIC "$VETEV/hra-hlidac" -o "$T"
head -1 "$T" | grep -q '^#!/bin/bash' && bash -n "$T" || { echo "Hlídač se nestáhl."; exit 1; }
install -m 755 "$T" /usr/local/sbin/hra-hlidac; rm -f "$T"

# hra-stahni: vydání soukromého repa jen přes API GitHubu s klíčem.
if command -v hra-stahni >/dev/null; then
	sed -i 's#^curl -fSL --retry 3 -\# -O "$U/server-linux.tar.zst" -O "$U/server-linux.tar.zst.sha256".*#for a in server-linux.tar.zst server-linux.tar.zst.sha256; do\n\tID=$(curl -fsS --retry 3 -H @/etc/hra-hlidac/github-hlavicka -H "Accept: application/vnd.github+json" https://api.github.com/repos/grrrrshadow/forclaude/releases/tags/server-$N | python3 -c "import json,sys; print(next(x[\\"id\\"] for x in json.load(sys.stdin)[\\"assets\\"] if x[\\"name\\"] == sys.argv[1]))" "$a") || { echo "CHYBA: build \#$N na GitHubu není."; exit 1; }\n\tcurl -fSL --retry 3 -\# -H @/etc/hra-hlidac/github-hlavicka -H "Accept: application/octet-stream" -o "$a" https://api.github.com/repos/grrrrshadow/forclaude/releases/assets/$ID\ndone#' /usr/local/sbin/hra-stahni
	bash -n /usr/local/sbin/hra-stahni && grep -q github-hlavicka /usr/local/sbin/hra-stahni && echo "hra-stahni stahuje s klíčem" || echo "POZOR: hra-stahni se nepodařilo upravit"
fi
# hra-postav: git s klíčem v proměnných prostředí (ne v příkazové řádce, ne v .git/config); git GitHubu chce Basic.
cat > /usr/local/sbin/hra-git-hlavicka <<'P'
#!/bin/bash
# Hlavička pro git ke klíči serveru (/etc/hra-hlidac/github-hlavicka): Authorization: Basic x-access-token:<klíč>.
printf 'Authorization: Basic %s' "$(printf 'x-access-token:%s' "$(sed -n 's/^Authorization: Bearer //p' /etc/hra-hlidac/github-hlavicka | tr -d '\r\n')" | base64 -w0)"
P
chmod 755 /usr/local/sbin/hra-git-hlavicka
if ! grep -q hra-git-hlavicka /usr/local/sbin/hra-postav; then
	sed -i 's#^jako() { runuser -u ottd -- env HOME=$D#jako() { runuser -u ottd -- env GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=http.https://github.com/.extraHeader GIT_CONFIG_VALUE_0="$(hra-git-hlavicka)" HOME=$D#' /usr/local/sbin/hra-postav
fi
bash -n /usr/local/sbin/hra-postav && grep -q hra-git-hlavicka /usr/local/sbin/hra-postav && echo "hra-postav stahuje s klíčem" || echo "POZOR: hra-postav se nepodařilo upravit"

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
