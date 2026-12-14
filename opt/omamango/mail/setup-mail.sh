#!/usr/bin/env bash
# setup-mail.sh: optional mail setup for omamango. Idempotent and additive.
# Usage: setup-mail.sh [--install] [--desktop-client]
#   --install         pacman -S --needed aerc isync himalaya goimapnotify
#   --desktop-client  write placeholder example configs to /opt/omamango/mail/examples only
# Without options it only prints how to autostart mail-notify. ~/.config is never touched.
set -eu

DIR=/opt/omamango/mail
EX="$DIR/examples"
PKGS="aerc isync himalaya goimapnotify"
INSTALL=0
DESKTOP=0

for arg in "$@"; do
  case "$arg" in
    --install) INSTALL=1 ;;
    --desktop-client) DESKTOP=1 ;;
    -h|--help) echo "Usage: $0 [--install] [--desktop-client]"; exit 0 ;;
    *) echo "unknown option: $arg" >&2; exit 2 ;;
  esac
done

write_if_absent() { # $1 = path; file content on stdin
  if [ -e "$1" ]; then
    cat >/dev/null
    echo "kept existing $1"
  else
    cat >"$1"
    echo "wrote $1"
  fi
}

if [ "$INSTALL" -eq 1 ]; then
  # shellcheck disable=SC2086
  pacman -S --needed $PKGS
fi

if [ "$DESKTOP" -eq 1 ]; then
  mkdir -p "$EX"
  write_if_absent "$EX/accounts.conf" <<'EOF'
# aerc account example. PLACEHOLDER values: replace them yourself.
[Gmail]
from = you@gmail.com
source = imaps://you@gmail.com@imap.gmail.com
source-cred-cmd = <PLACEHOLDER: command that prints your app password or OAuth2 token>
EOF
  write_if_absent "$EX/mbsyncrc" <<'EOF'
# isync example. PLACEHOLDER values: replace them yourself.
IMAPAccount gmail
Host imap.gmail.com
Port 993
User you@gmail.com
AuthMechs XOAUTH2
PassCmd "<PLACEHOLDER: command that prints an OAuth2 access token or app password>"
TLSType IMAPS
CertificateFile /etc/ssl/certs/ca-certificates.crt

IMAPStore gmail-remote
Account gmail

MaildirStore gmail-local
Path ~/Mail/gmail/
Inbox ~/Mail/gmail/INBOX

Channel gmail
Far :gmail-remote:
Near :gmail-local:
Patterns *
Create Near
Expunge None
SyncState *
EOF
  write_if_absent "$EX/goimapnotify.json" <<'EOF'
{
  "host": "imap.gmail.com",
  "port": 993,
  "tls": true,
  "tlsOptions": { "rejectUnauthorized": true },
  "username": "you@gmail.com",
  "passwordCmd": "<PLACEHOLDER: command that prints the password or token>",
  "xoauth2": true,
  "boxes": ["INBOX"],
  "onNewMail": "notify-send -a mail -c email.arrived -i mail-unread 'New mail' 'You have new mail'",
  "onNewMailPost": ""
}
EOF
fi

cat <<EOF

mail-notify watch must run in a window that stays open (no systemd here).
Autostart it:
  Hyprland, in hyprland.lua:
    hl.exec_cmd("$DIR/mail-notify watch")
  Mango, in its config:
    exec-once=$DIR/mail-notify watch
Dry run first, to see what would be sent:
  $DIR/mail-notify --dry-run
EOF
