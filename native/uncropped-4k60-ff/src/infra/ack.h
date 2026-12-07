#ifndef R326_ACK_H
#define R326_ACK_H
#include <stdint.h>
#include <stddef.h>
typedef uint32_t W;
typedef uint64_t Q;
struct ack_tag { Q generation,out;W index,handle,magic,reserved;W transfer[2],frame[3],instance[2],channel; };
struct ack { Q sequence;struct ack_tag tag;W request[26]; };
struct ack_wire { uint16_t group,opcode,bytes,reserved;struct ack value; };
enum { ACK_STORE=0x3261,ACK_QUERY=0x3262,ACK_GROUP=0x2003,ACK_OPCODE=0x7f03 };
_Static_assert(sizeof(struct ack_tag)==64,"frame tag ABI");
_Static_assert(sizeof(struct ack)==176,"request completion ABI");
_Static_assert(sizeof(struct ack_wire)==184,"completion transport ABI");
static inline W equal104(const W *a,const W *b){for(W i=0;i<26;i++)if(a[i]!=b[i])return 0;return 1;}
static inline Q transfer(const struct ack *a){return (Q)a->tag.transfer[0]|((Q)a->tag.transfer[1]<<32);}
/* reserved=1 is a terminal restart notice, never a successful completion. */
static inline W valid_ack(const struct ack *a){return a->sequence&&a->tag.generation&&a->tag.out&&a->tag.index<40&&a->tag.handle!=UINT32_MAX&&a->tag.magic==0x52332202&&a->tag.reserved<=1&&a->tag.channel==0&&transfer(a)&&(a->tag.frame[1]|a->tag.frame[2])&&(a->tag.instance[0]|a->tag.instance[1]);}
#endif
