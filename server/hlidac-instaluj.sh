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

cat > /usr/local/sbin/hra-hlidac <<'P'
#!/bin/bash
# Jedno kolo hlídače (spouští časovač hra-hlidac.timer).
set -uo pipefail
ZDROJ=https://raw.githubusercontent.com/grrrrshadow/forclaude/claude/github-connection-check-m6m898/server/rizeni.txt
D=/srv/ottd; DATA=$D/data; STAV=$D/hlidac.stav; ZAMEK=$D/hlidac.prekladam
T=$(mktemp); trap 'rm -f "$T"' EXIT
curl -fsSL --max-time 30 --max-filesize 4096 "$ZDROJ" -o "$T" || { echo "rizeni.txt se nestáhl"; exit 0; }

hodnota() { sed -n "s/^$1=//p" "$T" | head -1 | tr -d '\r'; }
SHA=$(hodnota sha); BUILD=$(hodnota build); JMENO=$(hodnota server_name); TYP=$(hodnota game_type); JOIN=$(hodnota max_join_time)

# Nastavení OpenTTD: klíč v sekci [network] souboru; vrací 0, když se něco změnilo.
nastav() { # soubor klic hodnota
	local f=$1 k=$2 v=$3
	[ -f "$f" ] || printf '[network]\n' > "$f"
	grep -q '^\[network\]' "$f" || printf '\n[network]\n' >> "$f"
	if awk -v k="$k" -v v="$v" '/^\[/{s=($0=="[network]")} s && $0 ~ "^"k" *=" {sub(/^[^=]*= */,""); if ($0==v) f=1} END{exit !f}' "$f"; then return 1; fi
	awk -v k="$k" -v v="$v" '
		/^\[/ { if (s && !hotovo) { print k " = " v; hotovo=1 } s=($0=="[network]") }
		s && $0 ~ "^"k" *=" { if (!hotovo) { print k " = " v; hotovo=1 } next }
		{ print }
		END { if (s && !hotovo) print k " = " v }' "$f" > "$f.novy" && chown ottd:ottd "$f.novy" && chmod 600 "$f.novy" && mv "$f.novy" "$f"
	echo "nastaveno: $k = $v"
	return 0
}

ZMENA=0
if [[ -n $JMENO ]]; then
	[[ $JMENO =~ ^[A-Za-z0-9\ ._-]{1,40}$ ]] && { nastav $DATA/openttdDecouple_private.cfg server_name "$JMENO" && ZMENA=1; } || echo "server_name zahozeno"
fi
if [[ -n $TYP ]]; then
	[[ $TYP =~ ^(invite-only|local|public)$ ]] && { nastav $DATA/openttd.cfg server_game_type "$TYP" && ZMENA=1; } || echo "game_type zahozeno"
fi
if [[ -n $JOIN ]]; then
	[[ $JOIN =~ ^[0-9]{3,5}$ ]] && { nastav $DATA/openttd.cfg max_join_time "$JOIN" && ZMENA=1; } || echo "max_join_time zahozeno"
fi

if [[ $SHA =~ ^[0-9a-f]{40}$ && $BUILD =~ ^[0-9]+$ ]]; then
	if [ "$(cat $STAV 2>/dev/null)" != "$SHA $BUILD" ] && [ ! -e $ZAMEK ]; then
		echo "přestavuji na build #$BUILD ($SHA)"; touch $ZAMEK
		# Nastavení se projeví restartem uvnitř hra-postav.
		# Hotový build z vydání server-<číslo> (smaže se, jakmile ho server stáhne), jinak překlad na serveru.
		if command -v hra-stahni >/dev/null && hra-stahni "$BUILD"; then echo "$SHA $BUILD" > $STAV; ZMENA=0
		elif hra-postav "$SHA" "$BUILD"; then echo "$SHA $BUILD" > $STAV; ZMENA=0
		else echo "přestavba selhala"; fi
		rm -f $ZAMEK
	fi
elif [[ -n $SHA || -n $BUILD ]]; then
	echo "sha/build zahozeno"
fi

if [ $ZMENA = 1 ]; then echo "restartuji server (hra se uloží)"; systemctl restart ottd; fi
exit 0
P
chmod 755 /usr/local/sbin/hra-hlidac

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
echo "Hlídač běží. Záznam: journalctl -u hra-hlidac -f"
