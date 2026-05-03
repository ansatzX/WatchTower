vim9script

# Watchtower Vim9 Plugin
# One-shot analysis of Slurm job scripts via watchtower CLI
#
# INSTALL (vim-plug):
#   Plug 'yourname/watchtower', { 'rtp': 'vim', 'on': ['Watchtower', 'WatchtowerCheck'] }
#
# COMMANDS:
#   :Watchtower [prompt]   Send buffer + prompt to watchtower CLI
#   :WatchtowerCheck        Same with default Slurm-check prompt

if exists('g:loaded_watchtower')
    finish
endif
g:loaded_watchtower = 1

def Watchtower(prompt = "")
    if prompt == ""
        prompt = "检查这个 Slurm 作业配置"
    endif

    # Save current buffer to temp file
    var tmpfile = tempname() .. ".sbatch"
    silent! execute "write " .. fnameescape(tmpfile)

    # Run watchtower --message
    var binary = get(g:, 'watchtower_binary', 'watchtower')
    var cmd = shellescape(binary) .. " --message " .. shellescape(prompt) .. " < " .. shellescape(tmpfile)
    var output = system(cmd)

    # Clean up temp
    delete(tmpfile)

    # Create result window (bottom split, 40% height)
    botright new
    execute "resize " .. max([10, &lines * 40 / 100])
    setlocal buftype=nofile bufhidden=wipe noswapfile nowrap
    setlocal filetype=watchtower

    # Insert output
    setline(1, split(output, "\n"))

    # Map q to close
    nnoremap <buffer> q :close<CR>

    # Return to original window
    wincmd p
enddef

command! -nargs=? Watchtower Watchtower(<q-args>)
command! WatchtowerCheck Watchtower("检查这个 Slurm 作业配置")
