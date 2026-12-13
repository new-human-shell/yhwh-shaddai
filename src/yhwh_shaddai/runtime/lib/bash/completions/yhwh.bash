_yhwh_complete() {
    local current="${2-${COMP_WORDS[COMP_CWORD]}}" kind value candidate attached='' word binary=${1-${COMP_WORDS[0]}}
    local -a words
    local i
    COMPREPLY=()
    case ${binary##*/} in
        getat) words=(get at) ;;
        setat) words=(set at) ;;
        yhwh-*) word=${binary##*/}; words=("${word#yhwh-}") ;;
        *) words=() ;;
    esac
    for ((i=1; i<COMP_CWORD; i++)); do
        word=${COMP_WORDS[i]}
        # Readline splits NAME=VALUE into three words by default.
        if [[ $word == '=' && $i -gt 1 && ${COMP_WORDS[i-1]} == -* ]]; then
            if (( i + 1 < COMP_CWORD )); then
                unset 'words[${#words[@]}-1]'
                words+=("${COMP_WORDS[i-1]}=${COMP_WORDS[++i]}")
            fi
        else
            words+=("$word")
        fi
    done
    if [[ $current == -*=* ]]; then
        words+=("${current%%=*}")
        attached="${current%%=*}="
        current=${current#*=}
    elif [[ $current == '=' && ${COMP_WORDS[COMP_CWORD-1]} == -* ]]; then
        current=''
        attached='='
    fi
    while IFS=$'\t' read -r kind value; do
        case $kind in
            value)
                [[ $value == "$current"* ]] && COMPREPLY+=("$attached$value")
                ;;
            directory|file)
                [[ $kind == directory ]] && kind=-d || kind=-f
                while IFS= read -r candidate; do
                    COMPREPLY+=("$attached$candidate")
                done < <(compgen "$kind" -- "$current")
                compopt -o filenames 2>/dev/null || :
                ;;
        esac
    done < <(command yhwh _complete --shell "${words[@]}" 2>/dev/null)
    return 0
}
complete -F _yhwh_complete yhwh
complete -F _yhwh_complete getat setat yhwh-el yhwh-three yhwh-gtk yhwh-obsidian yhwh-shdi yhwh-shaddai
