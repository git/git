/* SPDX-License-Identifier: GPL-2.0-only */
/* Loopback cross-architecture handshake fixture. Build this file with
 * xfnoise.c and xfcrypto.c for each target. Start responder without args,
 * pass the printed port to the other build. Only synthetic test keys. */
#include "xfpeer_int.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int main(int argc,char **argv)
{
	static const unsigned char client_key[32]={0x21},server_key[32]={0x42},space[16]={0x7b};
	static const unsigned char hello[]="F1-AArch64/x86_64";
	static const unsigned char response[]="bidirectional Noise IK";
	struct sockaddr_in a={0};
	struct xp_session session;
	socklen_t alen=sizeof(a);
	unsigned char server_pub[32],client_pub[32],buf[64];
	size_t n=0;
	int listener=-1,fd=-1,client=argc==2,rc=1;
	if(argc>2) return 2;
	fd=socket(AF_INET,SOCK_STREAM,0);
	if(fd<0) return 3;
	xf_public(server_pub,server_key);
	xf_public(client_pub,client_key);
	a.sin_family=AF_INET;
	a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
	if(client) {
		unsigned port=(unsigned)strtoul(argv[1],NULL,10);
		if(!port || port>65535) goto done;
		a.sin_port=htons((unsigned short)port);
		if(connect(fd,(struct sockaddr*)&a,sizeof(a))) goto done;
	} else {
		listener=fd;fd=-1;
		if(bind(listener,(struct sockaddr*)&a,sizeof(a)) || listen(listener,1) ||
		   getsockname(listener,(struct sockaddr*)&a,&alen)) goto done;
		printf("%u\n",(unsigned)ntohs(a.sin_port));fflush(stdout);
		fd=accept(listener,NULL,NULL);
		if(fd<0) goto done;
	}
	if(xp_handshake(&session,fd,client,client?client_key:server_key,client?server_pub:NULL,space)) goto done;
	if(memcmp(session.remote,client?server_pub:client_pub,32)) goto done;
	if(client) {
		if(xp_send(&session,hello,sizeof(hello)) || xp_recv(&session,buf,sizeof(buf),&n) ||
		   n!=sizeof(response) || memcmp(buf,response,n)) goto done;
	} else {
		if(xp_recv(&session,buf,sizeof(buf),&n) || n!=sizeof(hello) || memcmp(buf,hello,n) ||
		   xp_send(&session,response,sizeof(response))) goto done;
	}
	rc=0;
done:
	if(listener>=0) close(listener);
	if(fd>=0) close(fd);
	return rc;
}
