# Source this after compinit.
_yhwh() {
    local binary=${words[1]:t} kind value directory file attached
    local -a args candidates
    case $binary in
        getat) args=(get at) ;;
        setat) args=(set at) ;;
        yhwh-*) args=("${binary#yhwh-}") ;;
    esac
    if (( CURRENT > 2 )); then args+=("${(@)words[2,CURRENT-1]}"); fi
    if [[ $PREFIX == -*=* ]]; then
        attached="${PREFIX%%=*}="
        args+=("${attached%=}")
        compset -P "$attached"
    fi
    while IFS=$'\t' read -r kind value; do
        case $kind in
            value) candidates+=("$value") ;;
            directory) directory=1 ;;
            file) file=1 ;;
        esac
    done < <(command yhwh _complete --shell "${args[@]}" 2>/dev/null)
    local result=1
    if (( ${#candidates} )); then compadd -- "${candidates[@]}" && result=0; fi
    if [[ $file ]]; then _files && result=0
    elif [[ $directory ]]; then _files -/ && result=0
    fi
    return $result
}
compdef _yhwh yhwh getat setat yhwh-el yhwh-three yhwh-gtk yhwh-obsidian yhwh-shdi yhwh-shaddai
