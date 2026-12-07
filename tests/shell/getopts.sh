# getopts and option parsing.
parse() {
  local OPTIND opt verbose=0 file=""
  while getopts ":vf:n:" opt; do
    case $opt in
      v) verbose=$((verbose+1));;
      f) file=$OPTARG;;
      n) echo "n=$OPTARG";;
      :) echo "missing arg for -$OPTARG";;
      \?) echo "unknown -$OPTARG";;
    esac
  done
  shift $((OPTIND - 1))
  echo "verbose=$verbose file=$file rest=$*"
}
parse -v -f out.txt a b
parse -vv -fname -n 3 -- -x
parse -x -v
parse -f
parse plain args
