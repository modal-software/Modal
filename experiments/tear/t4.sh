for r in 1 2 3; do for cfg in "54000 40 9" "54000 200 5" "2000 3500 5"; do for m in fio lock steal; do for w in 1 2 4; do echo "$cfg | $(./tear $m $w $cfg 1)"; done; done; done; done
