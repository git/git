/* SPDX-License-Identifier: GPL-2.0-only */
/* Run in a private scratch directory supplied by the test runner. */
#define _GNU_SOURCE
#include "xfvault.h"
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/wait.h>
#ifdef XF_TEST_EXCHANGE_CRASH
#include <stdarg.h>
#include <sys/syscall.h>
#endif
#define CHECK(v) do { if(!(v)) { fprintf(stderr,"vault test %d failed: %s\n",__LINE__,#v); exit(1); } } while(0)
static const unsigned char receiver[1][32]={{1}},owner[32]={2},other[32]={3};
struct seen { struct xv_item item; unsigned n; };
static int seen_item(const struct xv_item *i,void *arg)
{
	struct seen *s=arg; s->item=*i; s->n++; return 0;
}
static int gate(const char *path,char kind,void *p) { (void)path; (void)kind; return *(const int*)p; }
#ifdef XF_TEST_EXCHANGE_CRASH
/* Test binary only: terminate after Linux has exchanged the directory inodes
 * but before the caller persists the receipt. No runtime fault switch ships. */
static int crash_on_exchange;
long __real_syscall(long number,...);
long __wrap_syscall(long number,...)
{
	va_list args;
	int od,nd; const char *old,*name; unsigned flags; long rc;
	CHECK(number==SYS_renameat2);
	va_start(args,number); od=va_arg(args,int); old=va_arg(args,const char *);
	nd=va_arg(args,int); name=va_arg(args,const char *); flags=va_arg(args,unsigned);
	va_end(args);
	rc=__real_syscall(number,od,old,nd,name,flags);
	if(!rc && crash_on_exchange && flags==2) _exit(88);
	return rc;
}
#endif
static unsigned count_type(const char *dir,char type)
{
	unsigned n=0; struct dirent *e; DIR *d=opendir(dir); CHECK(d);
	while((e=readdir(d))) if(e->d_name[0]==type && e->d_name[1]=='-') n++;
	CHECK(!closedir(d)); return n;
}
static void make_file(const char *path,const char *text)
{
	FILE *f=fopen(path,"wb"); CHECK(f); CHECK(fwrite(text,1,strlen(text),f)==strlen(text)); CHECK(!fclose(f));
}
static void has_text(const char *path,const char *text)
{
	char buf[512]={0}; FILE *f=fopen(path,"rb"); CHECK(f); CHECK(fread(buf,1,sizeof(buf)-1,f)==strlen(text));
	CHECK(!strcmp(buf,text)); CHECK(!fclose(f));
}
static struct seen list(const struct xv_ctx *c,const unsigned char *peer)
{
	struct seen s; memset(&s,0,sizeof(s)); CHECK(!xv_list(c,peer,seen_item,&s)); return s;
}
static int import(const struct xv_ctx *a,const struct xv_ctx *b,struct xv_item *i,int sealed,int deny)
{
	int fd,rc; unsigned char key[32];
	CHECK(!xv_export(a,receiver[0],i->share,i->version,i->epoch,&fd,key));
	rc=xv_receive(b,owner,i,key,fd,sealed,gate,&deny); close(fd); return rc;
}
int main(void)
{
	struct xv_ctx a={.store="store-a",.root="work-a",.wrap={4}};
	struct xv_ctx b={.store="store-b",.root="work-b",.wrap={5}};
	struct seen s;
	struct xv_item i,prior;
	const unsigned char peers[2][32]={{1},{3}}; uint64_t limit;
	unsigned char key[32],badbyte;
	int f,deny=0;
	FILE *temp;
	CHECK(!mkdir(a.root,0700) && !mkdir(b.root,0700) && !mkdir(a.store,0700) && !mkdir(b.store,0700));
	CHECK(!mkdir("work-a/CAD",0700) && !mkdir("work-a/CAD/empty",0700) && !mkdir("work-a/CAD/sub",0700));
	make_file("work-a/CAD/sub/model.step","private model for selected users");
	CHECK(xv_path_ok("本机/标定.json") && !xv_path_ok("../escape") && !xv_path_ok("a/.GiT/index") && !xv_path_ok("bad/nul.txt"));
	CHECK(!xv_add(&a,"CAD",receiver,1,1,0,0,1));
	CHECK(!list(&a,NULL).n);
	CHECK(!xv_add(&a,"CAD",receiver,1,1,0,0,0));
	CHECK(!list(&a,other).n && !list(&b,NULL).n);
	s=list(&a,receiver[0]); CHECK(s.n==1); i=s.item; CHECK(i.kind=='d');
	CHECK(xv_add(&a,"CAD/sub/model.step",NULL,0,0,0,0,0)==3);
	CHECK(xv_export(&a,other,i.share,i.version,i.epoch,&f,key)==5);
	CHECK(!xv_add(&a,"CAD",NULL,0,0,0,0,0));
	prior=i; i=list(&a,receiver[0]).item; CHECK(!memcmp(&i,&prior,sizeof(i)));
	CHECK(!import(&a,&b,&i,1,0)); CHECK(access("work-b/CAD",F_OK)!=0);
	{
		DIR *d=opendir(b.store); struct dirent *e; int removed=0;
		CHECK(d);
		while((e=readdir(d))) if(e->d_name[0]=='v' && e->d_name[1]=='-') {
			CHECK(!unlinkat(dirfd(d),e->d_name,0)); removed++;
		}
		CHECK(!closedir(d) && removed==1);
		/* Model receiver GC or disk loss of only the immutable cache object. */
		CHECK(!import(&a,&b,&i,1,0) && count_type(b.store,'v')==1);
	}
	CHECK(!list(&b,other).n && list(&b,NULL).n==1);
	prior=list(&b,NULL).item; CHECK(!prior.materialized);
	CHECK(!xv_restore_mode(&b,&prior,1,NULL,NULL) && access("work-b/CAD",F_OK)!=0);
	CHECK(!xv_restore(&b,&prior,gate,&deny));
	has_text("work-b/CAD/sub/model.step","private model for selected users"); CHECK(list(&b,NULL).item.materialized);
	CHECK(!import(&a,&b,&i,0,0));
	CHECK(!access("work-b/CAD/empty",F_OK));
	make_file("work-a/CAD/sub/model.step","revised private data"); make_file("work-b/CAD/extra","local only");
	CHECK(!xv_add(&a,"CAD",NULL,0,0,0,0,0));
	i=list(&a,receiver[0]).item; CHECK(memcmp(i.version,prior.version,16));
	CHECK(xv_allowed(&a,receiver[0],prior.share,prior.version,prior.epoch)==5);
	CHECK(import(&a,&b,&i,0,0)==3); has_text("work-b/CAD/extra","local only"); CHECK(!unlink("work-b/CAD/extra"));
	CHECK(import(&a,&b,&i,0,3)==3);
	#ifdef XF_TEST_EXCHANGE_CRASH
	{
		pid_t c=fork(); int status;
		CHECK(c>=0);
		if(!c) { crash_on_exchange=1; (void)import(&a,&b,&i,0,0); _exit(1); }
		CHECK(waitpid(c,&status,0)==c && WIFEXITED(status) && WEXITSTATUS(status)==88);
		CHECK(count_type(b.store,'j')==1 && count_type(b.store,'p')==1);
		CHECK(!xv_gc(&b) && !count_type(b.store,'j') && !count_type(b.store,'p'));
		has_text("work-b/CAD/sub/model.step","revised private data");
	}
#endif
	CHECK(!import(&a,&b,&i,0,0)); has_text("work-b/CAD/sub/model.step","revised private data");
	CHECK(!xv_del(&a,"CAD") && !list(&a,NULL).n); has_text("work-a/CAD/sub/model.step","revised private data");
	CHECK(!xv_clean(&b)); has_text("work-b/CAD/sub/model.step","revised private data");
	make_file("work-a/private","single secret");
	CHECK(!xv_add(&a,"private",receiver,1,1,(uint64_t)time(NULL)-1,1,0)); CHECK(list(&a,NULL).n==1 && !list(&a,receiver[0]).n);
	CHECK(count_type(a.store,'v')==1 && !xv_gc(&a) && !count_type(a.store,'v'));
	CHECK(!xv_add(&a,"private",receiver,1,1,0,1,0)); i=list(&a,receiver[0]).item;
	CHECK(xv_add_via(&a,"private",receiver,1,1,0,0,1,&peers[1],1,1)==2);
	CHECK(!xv_add_via(&a,"private",peers,2,1,0,0,0,&peers[1],1,1)); i=list(&a,receiver[0]).item;
	CHECK(!xv_permit(&a,other,receiver[0],i.share,i.version,i.epoch,&limit) && !limit);
	CHECK(xv_permit(&a,receiver[0],other,i.share,i.version,i.epoch,&limit)==5);
	CHECK(!xv_export(&a,receiver[0],i.share,i.version,i.epoch,&f,key));
	temp=tmpfile(); CHECK(temp);
	while(read(f,&badbyte,1)==1) CHECK(fwrite(&badbyte,1,1,temp)==1);
	CHECK(!fseek(temp,-1,SEEK_END)); CHECK(fread(&badbyte,1,1,temp)==1); badbyte^=42;
	CHECK(!fseek(temp,-1,SEEK_END) && fwrite(&badbyte,1,1,temp)==1 && !fflush(temp)); rewind(temp);
	CHECK(xv_receive(&b,owner,&i,key,fileno(temp),0,gate,&deny)==6); CHECK(access("work-b/private",F_OK)!=0); CHECK(!list(&b,NULL).n); fclose(temp); close(f);
	CHECK(!symlink("private","work-a/sym")); CHECK(xv_add(&a,"sym",NULL,0,0,0,0,0)==2);
	CHECK(!xv_digest(&a,receiver[0],i.share,i.version,i.epoch,key) && !memcmp(key,i.digest,32));
	prior=i; prior.digest[0]^=7; CHECK(import(&a,&b,&prior,0,0)==6);
	make_file("work-b/PRIVATE","case alias"); CHECK(import(&a,&b,&i,0,0)==3);
	has_text("work-b/PRIVATE","case alias"); CHECK(!unlink("work-b/PRIVATE"));
	CHECK(!symlink("../work-a/private","work-b/private"));
	CHECK(import(&a,&b,&i,0,0)==3); CHECK(!unlink("work-b/private"));
	CHECK(!import(&a,&b,&i,0,0)); has_text("work-b/private","single secret");
	CHECK(!xv_cached(&b,owner,i.share,i.version,i.epoch,&f,NULL)); close(f);
	CHECK(xv_cached(&b,other,i.share,i.version,i.epoch,&f,key)==5);
	CHECK(!xv_add(&a,"private",NULL,0,1,0,0,0)); CHECK(!list(&a,receiver[0]).n);
	CHECK(!xv_clean(&a) && !xv_clean(&b)); CHECK(!list(&a,NULL).n && !list(&b,NULL).n);
	puts("vault: path privacy, stable version, directory and single-file round trip, conflicts/retry, expiry, peer ACL, tamper, symlinks, sealed cache, clean/del passed");
	return 0;
}
