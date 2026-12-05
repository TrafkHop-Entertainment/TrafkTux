#
# ~/.bashrc
#

# If not running interactively, don't do anything
[[ $- != *i* ]] && return

alias ls='ls --color=auto'
alias grep='grep --color=auto'

# Standard-Prompt (wird von Starship überschrieben, dient als Fallback)
PS1='[\u@\h \W]\$ '

# Hugging Face CLI (nutzt $HOME, damit es für jeden User passt)
export PATH="$HOME/.local/bin:$PATH"

# Starship Prompt für Bash aktivieren
eval "$(starship init bash)"