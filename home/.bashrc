export OMARCHY_PATH=/root/.local/share/omarchy
export EDITOR=omarchy-edit VISUAL=omarchy-edit
[[ $- != *i* ]] && return
[[ -f $OMARCHY_PATH/default/bash/rc ]] && source "$OMARCHY_PATH/default/bash/rc"
