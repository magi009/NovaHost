#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "lwip/tcp.h"
#include "lwip/pbuf.h"
#include "novahost.h"
#include "novaconfig.h"
uint8_t fake_flash[4u*1024*1024]; uint32_t fake_ms;
void flash_range_erase(uint32_t off, size_t n){ memset(fake_flash+off,0xFF,n); }
void flash_range_program(uint32_t off, const uint8_t *d, size_t n){ for(size_t i=0;i<n;i++) fake_flash[off+i]&=d[i]; }
bool usb_msc_mounted(void){return true;} int novahost_wifi_clients(void){return 2;} void novahost_activity(void){}
void uploader_start(void){ printf("[uploader_start llamado]\n"); }
void uploader_cancel(void){ printf("[uploader_cancel llamado]\n"); }
void uploader_progress(int*i,int*c,uint64_t*s,uint64_t*t){ if(i)*i=0; if(c)*c=0; if(s)*s=0; if(t)*t=0; }
const char *uploader_state_str(void){ return "inactivo"; }
const char *uploader_last_error(void){ return ""; }
int uploader_ok_count(void){ return 0; } int uploader_fail_count(void){ return 0; }
const char *novahost_wifi_status(void){ return "Wi-Fi AP 'NovaKaiHEN'  IP 192.168.4.1"; }
uint32_t novahost_ip(void){ return 0xC0A80401; } bool novahost_wifi_up(void){ return true; }
novaconfig_t g_cfg;
void config_defaults(novaconfig_t*c){ memset(c,0,sizeof(*c)); c->target_port=8080; c->send_raw=true; strcpy(c->http_path,"/"); c->timeout_ms=8000; c->retries=2; }
bool config_save(void){ return true; }
uint32_t lwip_htonl(uint32_t x){ return __builtin_bswap32(x); }
char *ip4addr_ntoa(const ip4_addr_t*a){ static char b[16]; uint32_t v=a->addr; sprintf(b,"%u.%u.%u.%u",(v)&0xff,(v>>8)&0xff,(v>>16)&0xff,(v>>24)&0xff); return b; }
int ip4addr_aton(const char*s,ip4_addr_t*a){ unsigned x[4]; if(sscanf(s,"%u.%u.%u.%u",&x[0],&x[1],&x[2],&x[3])!=4)return 0; a->addr=x[0]|(x[1]<<8)|(x[2]<<16)|((uint32_t)x[3]<<24); return 1; }
static tcp_accept_fn acc; static tcp_recv_fn rcv; static tcp_sent_fn snt; static void *carg; static int closed, aborted;
static struct tcp_pcb lpcb, cpcb; static char *outb; static size_t outn;
struct tcp_pcb *tcp_new_ip_type(u8_t t){return &lpcb;}
err_t tcp_bind(struct tcp_pcb *p,const ip_addr_t *a,u16_t port){return ERR_OK;}
const ip_addr_t ip_addr_any = IPADDR4_INIT(0);
struct tcp_pcb *tcp_listen_with_backlog(struct tcp_pcb *p,u8_t b){return &lpcb;}
void tcp_accept(struct tcp_pcb *p,tcp_accept_fn f){acc=f;}
void tcp_arg(struct tcp_pcb *p,void*a){carg=a;} void tcp_recv(struct tcp_pcb*p,tcp_recv_fn f){rcv=f;} void tcp_sent(struct tcp_pcb*p,tcp_sent_fn f){snt=f;}
void tcp_err(struct tcp_pcb*p,tcp_err_fn f){} void tcp_poll(struct tcp_pcb*p,tcp_poll_fn f,u8_t i){} void tcp_setprio(struct tcp_pcb*p,u8_t x){}
err_t tcp_close(struct tcp_pcb*p){closed=1;return ERR_OK;} void tcp_abort(struct tcp_pcb*p){aborted=1;}
void tcp_recved(struct tcp_pcb*p,u16_t l){} err_t tcp_output(struct tcp_pcb*p){return ERR_OK;}
static int chunk=3000; static u16_t test_port=80;
err_t tcp_write(struct tcp_pcb*p,const void*d,u16_t l,u8_t f){ if(l>p->snd_buf) return ERR_MEM; outb=realloc(outb,outn+l); memcpy(outb+outn,d,l); outn+=l; p->snd_buf-=l; p->snd_queuelen++; return ERR_OK;}
u16_t pbuf_copy_partial(const struct pbuf*b,void*d,u16_t l,u16_t o){memcpy(d,(char*)b->payload+o,l);return l;}
u8_t pbuf_free(struct pbuf*p){return 1;}
char *ipaddr_ntoa_r(const ip_addr_t*a,char*b,int n){strcpy(b,"192.168.4.16");return b;}
static void request(const char *req, int show){
  memset(&cpcb,0,sizeof cpcb); cpcb.snd_buf=chunk; cpcb.local_port=test_port; outn=0; closed=aborted=0;
  acc(NULL,&cpcb,ERR_OK);
  struct pbuf p={0}; p.payload=(void*)req; p.tot_len=p.len=strlen(req);
  rcv(carg,&cpcb,&p,ERR_OK);
  int guard=0; while(!closed&&!aborted&&guard++<100000){ cpcb.snd_buf=chunk; cpcb.snd_queuelen=0; snt(carg,&cpcb,100);} 
  char *hdr_end = outb? memmem(outb,outn,"\r\n\r\n",4):NULL; size_t hl = hdr_end? hdr_end-outb+4:outn;
  printf("---- %.*s => total %zu bytes, body %zu, closed=%d aborted=%d\n", (int)(strchr(req,'\r')-req), req, outn, outn-hl, closed, aborted);
  fwrite(outb,1,show?outn:hl,stdout); if(show) printf("\n");
  if(!show && outn>hl){ uint32_t s=0; for(size_t i=hl;i<outn;i++) s=s*31+(uint8_t)outb[i]; printf("body sum=%08x\n",s);}
}
int main(){ config_defaults(&g_cfg); FILE*f=fopen("test_disk.img","rb"); fread(fake_flash+2*1024*1024,1,2*1024*1024,f); fclose(f);
  disk_init(); http_server_init();
  request("GET / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",1);
  request("GET /kaihen/Lullaby%20demo%20payload.bin HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",0);
  request("GET /kaihen/kaiHEN_big.bin?dl=1 HTTP/1.1\r\nhost: 192.168.4.1:80\r\n\r\n",0);
  request("GET /files/kaihen_BIG.bin HTTP/1.1\r\nHost: 192.168.4.1\r\nRange: bytes=1000-1999\r\n\r\n",0);
  request("GET /kaihen/README.TXT HTTP/1.1\r\nHost: novahost\r\nRange: bytes=-5\r\n\r\n",1);
  request("GET /kaihen/README.TXT HTTP/1.1\r\nHost: 192.168.4.1\r\nRange: bytes=50-\r\n\r\n",1);
  request("HEAD /kaihen/vacio.dat HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",1);
  request("GET /kaihen/%C3%91and%C3%BA%20%E2%80%93%20%C3%BCnicode%20%F0%9F%8E%B5.txt HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",1);
  request("GET /kaihen/sub%20folder HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",1);
  request("GET /api/files HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",1);
  request("GET /api/status HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",1);
  request("GET /api/send HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",1);
  request("GET /generate_204 HTTP/1.1\r\nHost: connectivitycheck.gstatic.com\r\n\r\n",1);
  request("GET /kaihen/../x HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",0);
  request("GET /nada HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",0);
  request("POST / HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",0);
  // busy
  uint8_t s[512]; disk_read_bytes(0x30000,s,512); disk_write_bytes(0x30000,s,512);
  request("GET /kaihen/README.TXT HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",0);
  fake_ms=5000; disk_task(); request("GET /kaihen/README.TXT HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",0);
  test_port=8080;
  request("GET / HTTP/1.1\r\nHost: ejemplo.com:8080\r\n\r\n",0);
  request("GET /README.TXT HTTP/1.1\r\nHost: 10.0.0.5:8080\r\n\r\n",0);
  request("GET /no-existe.bin HTTP/1.1\r\nHost: ejemplo.com:8080\r\n\r\n",0);
  test_port=80;
  chunk=200; request("GET /kaihen/seedsow.nro HTTP/1.1\r\nHost: 192.168.4.1\r\n\r\n",0);
}
