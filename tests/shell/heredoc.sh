# Here-documents and here-strings.
name=World
cat <<EOF
Hello, $name!
Sum: $((2 + 3))
Escaped: \$name and \\ backslash
Cmd: $(echo inside)
EOF
cat <<'EOF'
Literal $name $(echo no) \n
EOF
cat <<-EOF
	tabs are stripped
		for every line
	EOF
cat <<"END" | tr a-z A-Z
quoted delimiter $name
END
read -r first rest <<< "alpha beta gamma"
echo "$first | $rest"
tr a-z A-Z <<< "here string $name"
msg=$(cat <<'EOF'
a message with 'quotes' and "double" and $dollar
second line (parens)
EOF
)
echo "$msg"
while IFS== read -r k v; do echo "key=$k value=$v"; done <<EOF
host=example.org
port=8080
EOF
f() {
  cat <<EOF
in function: $1
EOF
}
f arg
cat <<EOF > out.txt
written to a file
EOF
cat out.txt
x=$(cat <<EOF
nested $(echo "subst")
EOF
)
echo "$x"
cat << EOF
spaces before delimiter word
EOF
