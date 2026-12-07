.text
.p2align 2
.global native_alloc,native_map,r322_lookup_gate,r322_send_gate,r322_consume_gate
native_alloc:
    stp x19,x30,[sp,#-16]!
    b alloc_resume
native_map:
    sub sp,sp,#0x30
    b map_resume
r322_lookup_gate:
    add x3,sp,#0x50
    b r322_lookup
r322_send_gate:
    add x3,sp,#0x50
    b r322_send
r322_consume_gate:
    mov x2,x20
    b r322_consume
