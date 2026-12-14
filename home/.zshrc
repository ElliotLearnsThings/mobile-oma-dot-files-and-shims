# ---------- environment ----------
export OMARCHY_PATH=/root/.local/share/omarchy
export PATH="$HOME/.local/bin:$PATH"
export EDITOR=nvim VISUAL=nvim SUDO_EDITOR=nvim
export MANPAGER='nvim +Man!'          # read man pages in Neovim
export LANG="${LANG:-C.UTF-8}"

# ---------- oh my zsh ----------
export ZSH="$HOME/.oh-my-zsh"
ZSH_THEME=""                           # starship draws the prompt
DISABLE_AUTO_UPDATE=true               # update by hand: omz update
HIST_STAMPS="yyyy-mm-dd"
COMPLETION_WAITING_DOTS=true

fpath+=("$ZSH/custom/plugins/zsh-completions/src")

plugins=(
  git                  # git aliases: gst, gco, gcm, glog, ...
  sudo                 # Esc Esc puts sudo in front of the last command
  fzf                  # Ctrl-R history, Ctrl-T files, Alt-C cd
  colored-man-pages
  command-not-found
  extract              # `x file.tar.gz` / `extract anything`
  vi-mode              # vi keys on the command line, like your old zshrc
  zsh-autosuggestions  # grey suggestions from history; → or Ctrl-F accepts
  zsh-syntax-highlighting  # must stay last
)

VI_MODE_SET_CURSOR=true                # block in normal mode, beam in insert
VI_MODE_RESET_PROMPT_ON_MODE_CHANGE=true
KEYTIMEOUT=1                           # no lag after pressing Esc

source "$ZSH/oh-my-zsh.sh"

# ---------- history ----------
HISTSIZE=50000
SAVEHIST=50000
setopt hist_ignore_all_dups hist_ignore_space share_history

# ---------- keys ----------
bindkey -M viins '^?' backward-delete-char   # backspace past insert point
bindkey -M viins '^F' autosuggest-accept
bindkey -M viins '^P' up-line-or-search
bindkey -M viins '^N' down-line-or-search
# `v` in normal mode (vi-mode) or Ctrl-X Ctrl-E edits the command in nvim
autoload -Uz edit-command-line; zle -N edit-command-line
bindkey -M viins '^X^E' edit-command-line

# ---------- neovim ----------
alias v="nvim ." vi=nvim vim=nvim
alias vz='nvim ~/.zshrc' vc='nvim ~/.config/nvim' vt='nvim ~/.tmux.conf'
# `vf` fuzzy-picks a file and opens it in nvim
vf() { local f; f=$(fd --type f --hidden --exclude .git | fzf --preview 'head -100 {}') && nvim "$f"; }

# ---------- handy ----------
alias ls='ls --color=auto' ll='ls -lah' la='ls -A'
alias ..='cd ..' ...='cd ../..'
alias t='tmux new -A -s main'          # attach to (or start) session "main"
alias lg=lazygit
pact()  { source .venv/bin/activate; }
pdact() { deactivate; }
killport() { lsof -ti :"$1" | xargs -r kill; }

# ---------- tools ----------
command -v mise     >/dev/null && eval "$(mise activate zsh)"   # claude, node tools, ...
command -v zoxide   >/dev/null && eval "$(zoxide init zsh)"     # `z dir`, `zi` to pick
command -v starship >/dev/null && eval "$(starship init zsh)"

# MATLAB R2026b (ARM beta) in the terminal, figures saved to /sdcard/Pictures/MATLAB
alias matlab="matlab-cli"

# Sync ~/Documents <-> /sdcard/Documents (phone storage); add --delete to mirror removals
alias docpush='rsync -rtv --no-perms --no-owner --no-group --modify-window=2 ~/Documents/ /sdcard/Documents/'
alias docpull='rsync -rtv --no-perms --no-owner --no-group --modify-window=2 /sdcard/Documents/ ~/Documents/'

# --- nvim-style editing on the command line (on top of oh-my-zsh's vi-mode) ---
# text objects: ci" da( yi' viw … work like in nvim
autoload -Uz select-bracketed select-quoted
zle -N select-bracketed; zle -N select-quoted
for km in viopp visual; do
  for c in {a,i}${(s..)^:-'()[]{}<>bB'}; do bindkey -M $km $c select-bracketed; done
  for c in {a,i}{\',\",\`}; do bindkey -M $km $c select-quoted; done
done
bindkey -M vicmd 'H' vi-first-non-blank      # H / L: start / end of line
bindkey -M vicmd 'L' vi-end-of-line
bindkey -M vicmd 'k' up-line-or-beginning-search    # j / k: history matching what's typed
bindkey -M vicmd 'j' down-line-or-beginning-search
autoload -Uz up-line-or-beginning-search down-line-or-beginning-search
zle -N up-line-or-beginning-search; zle -N down-line-or-beginning-search
bindkey -M vicmd 'U' redo                    # u undo, U redo
# vv in normal mode opens the line in nvim (vi-mode); Esc Esc = sudo (sudo plugin)

# start claude from ~/claude so its trust prompt is remembered (home folder trust is never saved)
claude() { (cd ~/claude && command claude "$@") }
