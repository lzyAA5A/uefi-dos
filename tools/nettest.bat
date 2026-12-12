ECHO ==========================================
ECHO   UEFI-DOS network self-test
ECHO   results are written to NETLOG.TXT / NETDNS.TXT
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
ECHO ==========================================
ECHO   the files to keep: NETLOG.TXT, NETDNS.TXT
ECHO ==========================================
TYPE \NETLOG.TXT
TYPE \NETDNS.TXT
