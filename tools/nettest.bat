ECHO ==========================================
ECHO   UEFI-DOS network self-test
ECHO   results are written to NETLOG.TXT / NETDNS.TXT / NETHTTP.TXT
ECHO ==========================================
ECHO
ECHO --- what medium is the card on ---
NET
ECHO
ECHO --- DHCP, ARP, ICMP (address-independent) ---
RUN64 TOOLS\NETBOOT.EXE --log \NETLOG.TXT
ECHO
ECHO --- the same, plus a DNS lookup ---
RUN64 TOOLS\NETBOOT.EXE --log \NETDNS.TXT --dns www.example.com
ECHO
ECHO --- the same, plus a TCP fetch: GET / from a real web server ---
RUN64 TOOLS\NETBOOT.EXE --log \NETHTTP.TXT --dns www.example.com --http www.example.com
ECHO
ECHO ==========================================
ECHO   the files to keep: NETLOG.TXT, NETDNS.TXT, NETHTTP.TXT
ECHO ==========================================
TYPE \NETLOG.TXT
TYPE \NETDNS.TXT
TYPE \NETHTTP.TXT
