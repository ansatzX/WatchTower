vim9script

# Auto-detect Slurm job script files

augroup WatchtowerDetect
    autocmd!
    autocmd BufNewFile,BufRead *.sbatch,*.slurm setlocal filetype=sh
    autocmd BufNewFile,BufRead *.sh
        \ if getline(1) =~ '^#SBATCH' || search('^#SBATCH', 'nw') > 0 |
        \     setlocal filetype=sh |
        \ endif
augroup END
