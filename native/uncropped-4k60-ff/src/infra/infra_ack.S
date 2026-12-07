.text
.global previous_dispatch
previous_dispatch:
    sub sp,sp,#0x130
    b previous_dispatch_continue
