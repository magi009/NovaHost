#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "lwip/tcp.h"
#include "novahost.h"
#include "novaconfig.h"
absolute_time_t get_absolute_time(void){return 0;}
uint8_t fake_flash[4u*1024*1024]; uint32_t fake_ms;
uint32_t to_ms_since_boot(absolute_time_t t){return fake_ms;}
void flash_range_erase(uint32_t o,size_t n){memset(fake_flash+o,0xFF,n);}
void flash_range_program(uint32_t o,const uint8_t*d,size_t n){for(size_t i=0;i<n;i++)fake_flash[o+i]&=d[i];}
uint32_t g_client=0; uint32_t netdiag_last_client_ip(void){return g_client;}
// tcp mock
static tcp_connected_fn con_cb; static tcp_sent_fn sent_cb; static tcp_recv_fn recv_cb; static tcp_err_fn err_cb; static void*carg;
static struct tcp_pcb cpcb; static ip_addr_t connected_ip; static u16_t connected_port;
static char *sent_buf; static size_t sent_len; static int closed,aborted,conn_count;
struct tcp_pcb *tcp_new_ip_type(u8_t t){return &cpcb;}
void tcp_arg(struct tcp_pcb*p,void*a){carg=a;}
void tcp_sent(struct tcp_pcb*p,tcp_sent_fn f){sent_cb=f;}
void tcp_recv(struct tcp_pcb*p,tcp_recv_fn f){recv_cb=f;}
void tcp_err(struct tcp_pcb*p,tcp_err_fn f){err_cb=f;}
void tcp_poll(struct tcp_pcb*p,tcp_poll_fn f,u8_t i){}
err_t tcp_connect(struct tcp_pcb*p,const ip_addr_t*ip,u16_t port,tcp_connected_fn f){con_cb=f; ip_addr_copy(connected_ip,*ip); connected_port=port; conn_count++; return ERR_OK;}
err_t tcp_write(struct tcp_pcb*p,const void*d,u16_t l,u8_t f){ if(l>p->snd_buf) return ERR_MEM; sent_buf=realloc(sent_buf,sent_len+l); memcpy(sent_buf+sent_len,d,l); sent_len+=l; p->snd_buf-=l; p->snd_queuelen++; return ERR_OK;}
err_t tcp_output(struct tcp_pcb*p){return ERR_OK;}
err_t tcp_close(struct tcp_pcb*p){closed++;return ERR_OK;}
void tcp_abort(struct tcp_pcb*p){aborted++;}
void tcp_recved(struct tcp_pcb*p,u16_t l){}
char*ipaddr_ntoa(const ip_addr_t*a){static char b[16]; const u8_t*o=(const u8_t*)&a->addr; sprintf(b,"%u.%u.%u.%u",o[0],o[1],o[2],o[3]); return b;}
uint32_t lwip_htonl(uint32_t x){ return __builtin_bswap32(x); }
u16_t pbuf_copy_partial(const struct pbuf*b,void*d,u16_t l,u16_t o){ memcpy(d,(const char*)b->payload+o,l); return l; }

static void drive(void){ // pump sent callbacks until idle
  for(int i=0;i<100000 && uploader_busy();i++){ cpcb.snd_buf=4000; cpcb.snd_queuelen=0; if(sent_cb) sent_cb(carg,&cpcb,100); uploader_task(); }
}
int main(){
  config_defaults(&g_cfg);
  FILE*f=fopen("test_disk.img","rb"); fread(fake_flash+2*1024*1024,1,2*1024*1024,f); fclose(f);
  disk_init();
  // auto target from last client
  g_client=(192u<<24)|(168<<16)|(4<<8)|10;
  printf("== modo crudo, auto destino ==\n"); uploader_set_mode(true);
  sent_len=0; conn_count=closed=0;
  uploader_start();
  // simulate each connection completing: call con_cb then drive; on close, start next handled by task
  int guard=0; size_t total_raw=0; int files_sent=0;
  while(uploader_busy() && guard++<200){ cpcb.snd_buf=4000; cpcb.snd_queuelen=0; if(con_cb){tcp_connected_fn cb=con_cb; con_cb=NULL; cb(carg,&cpcb,ERR_OK);} drive(); uploader_task(); }
  printf("destino=%s:%u conexiones=%d closed=%d bytes_crudos=%zu\n", ipaddr_ntoa(&connected_ip), connected_port, conn_count, closed, sent_len);
  // raw mode: sent bytes should have NO "POST " header
  printf("tiene_POST=%d\n", sent_buf && memmem(sent_buf,sent_len,"POST ",5)!=NULL);

  printf("== modo http ==\n"); uploader_set_mode(false); g_cfg.retries=0;
  sent_len=0; conn_count=closed=0; free(sent_buf); sent_buf=NULL;
  uploader_start();
  guard=0;
  while(uploader_busy() && guard++<300){ cpcb.snd_buf=4000; cpcb.snd_queuelen=0;
    if(con_cb){tcp_connected_fn cb=con_cb; con_cb=NULL; cb(carg,&cpcb,ERR_OK);} drive();
    // el receptor responde 200 OK y luego cierra
    static char ok200[]="HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";
    struct pbuf pb; pb.payload=ok200; pb.tot_len=pb.len=strlen(ok200); pb.next=NULL;
    if(recv_cb) recv_cb(carg,&cpcb,&pb,ERR_OK);
    if(recv_cb) recv_cb(carg,&cpcb,NULL,ERR_OK);
    uploader_task(); }
  printf("conexiones=%d tiene_POST=%d ok=%d fail=%d\n", conn_count, sent_buf&&memmem(sent_buf,sent_len,"POST ",5)!=NULL, uploader_ok_count(), uploader_fail_count());
  // la recursion debe haber incluido archivos de la subcarpeta: su ruta POST lleva "sub folder/"
  printf("tiene_subcarpeta=%d\n", sent_buf && memmem(sent_buf,sent_len,"sub folder/",11)!=NULL);

  // modo http con respuesta de error 500: debe fallar (no contar como exito)
  printf("== modo http error 500 ==\n"); g_cfg.retries=0;
  conn_count=0; uploader_start(); guard=0;
  while(uploader_busy() && guard++<300){ cpcb.snd_buf=4000; cpcb.snd_queuelen=0;
    if(con_cb){tcp_connected_fn cb=con_cb; con_cb=NULL; cb(carg,&cpcb,ERR_OK);} drive();
    static char e500[]="HTTP/1.1 500 Internal Server Error\r\n\r\n";
    struct pbuf pb; pb.payload=e500; pb.tot_len=pb.len=strlen(e500); pb.next=NULL;
    if(recv_cb) recv_cb(carg,&cpcb,&pb,ERR_OK);
    if(recv_cb) recv_cb(carg,&cpcb,NULL,ERR_OK);
    uploader_task(); }
  printf("http500 ok=%d fail=%d\n", uploader_ok_count(), uploader_fail_count());

  // cancelacion
  printf("== cancelacion ==\n"); uploader_set_mode(true); g_cfg.retries=0;
  uploader_start(); if(con_cb){tcp_connected_fn cb=con_cb;con_cb=NULL;cb(carg,&cpcb,ERR_OK);}
  uploader_cancel(); uploader_task();
  printf("cancel_busy=%d\n", uploader_busy());

  // manual target
  uploader_set_target("192.168.4.99",8080);
  uploader_set_mode(true);
  sent_len=0; conn_count=0; uploader_start(); guard=0;
  while(uploader_busy() && guard++<300){ cpcb.snd_buf=4000; cpcb.snd_queuelen=0; if(con_cb){tcp_connected_fn cb=con_cb;con_cb=NULL;cb(carg,&cpcb,ERR_OK);} drive(); uploader_task(); }
  printf("destino_manual=%s\n", ipaddr_ntoa(&connected_ip));
  return 0;
}
int ipaddr_aton(const char*s,ip_addr_t*a){unsigned x[4]; if(sscanf(s,"%u.%u.%u.%u",&x[0],&x[1],&x[2],&x[3])!=4)return 0; u8_t*o=(u8_t*)&a->addr; o[0]=x[0];o[1]=x[1];o[2]=x[2];o[3]=x[3]; return 1;}
u8_t pbuf_free(struct pbuf*p){return 1;}
