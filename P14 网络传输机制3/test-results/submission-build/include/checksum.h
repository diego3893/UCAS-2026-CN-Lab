#ifndef __CHECKSUM_H__
#define __CHECKSUM_H__

#include "types.h"
#include <string.h>

// calculate the checksum of the given buf, providing sum 
// as the initial value
static inline u16 checksum(u16 *buf, int nbytes, u32 sum)
{
	/* 先加入所有字节（包括奇数尾字节），最后统一循环回卷进位。 */
	const unsigned char *bytes = (const unsigned char *)buf;
	for(int i=0; i<nbytes/2; ++i){
		u16 word;
		memcpy(&word, bytes+2*i, sizeof(word));
		sum += word;
	}
	if(nbytes%2){
		u16 tail = 0;
		memcpy(&tail, bytes+nbytes-1, 1);
		sum += tail;
	}
	while(sum >> 16){ sum = (sum&0xffff)+(sum>>16); }
	return (u16)~sum;
}

#endif
