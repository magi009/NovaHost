#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "novahost.h"
uint8_t fake_flash[4u*1024*1024];
uint32_t fake_ms;

int erases;
void flash_range_erase(uint32_t off, size_t n){ memset(fake_flash+off,0xFF,n); erases++; }
void flash_range_program(uint32_t off, const uint8_t *d, size_t n){ for(size_t i=0;i<n;i++) fake_flash[off+i]&=d[i]; }
int main(int argc,char**argv){
  memset(fake_flash,0xFF,sizeof fake_flash);
  // pretend firmware at start: __flash_binary_end address = XIP_BASE+800KB
  FILE*f;
  if(argc>1){ f=fopen(argv[1],"rb"); fread(fake_flash+2*1024*1024,1,2*1024*1024,f); fclose(f); }
  disk_init();
  printf("erases=%d\n",erases);
  if(argc==1){ f=fopen("img.bin","wb"); fwrite(fake_flash+2*1024*1024,1,2*1024*1024,f); fclose(f); }
  static fat_entry_t e; fat_dir_t d;
  printf("root:\n"); fat_dir_open(&d,0); while(fat_dir_next(&d,&e)==1) printf("  [%02x] %s cl=%u size=%u\n",e.attr,e.name,e.cluster,e.size);
  if(fat_find("kaihen",&e)){ printf("kaihen cl=%u attr=%02x\n",e.cluster,e.attr); uint32_t dc=e.cluster;
    fat_dir_open(&d,dc); while(fat_dir_next(&d,&e)==1){ printf("  [%02x] '%s' cl=%u size=%u\n",e.attr,e.name,e.cluster,e.size);
      if(!(e.attr&0x10)){ // read file and compute checksum
        uint32_t rem=e.size, cl=e.cluster, sum=0; uint8_t buf[2048]; uint32_t cb=fat_cluster_bytes();
        while(rem){ uint32_t n=rem<cb?rem:cb; disk_read_bytes(fat_cluster_offset(cl),buf,n); for(uint32_t i=0;i<n;i++) sum=sum*31+buf[i]; rem-=n; if(rem) cl=fat_next_cluster(cl);} printf("     sum=%08x\n",sum);} }
  } else printf("no kaihen\n");
  if(argc>2){ if(fat_find(argv[2],&e)) printf("find '%s' ok size=%u\n",argv[2],e.size); else printf("find '%s' FAIL\n",argv[2]); }
  printf("free=%u total=%u type=%s\n",fat_free_bytes(),fat_total_bytes(),fat_type_name());
  // write path test: write 1 sector, check cache/read-back & flush
  uint8_t s[512]; memset(s,0xAB,512); disk_write_bytes(100*512+0x20000,s,512); uint8_t r[512]; disk_read_bytes(100*512+0x20000,r,512); printf("rb=%d busy=%d\n",!memcmp(s,r,512),disk_busy());
  fake_ms=300; disk_task(); printf("after flush flash=%d\n", fake_flash[2*1024*1024+0x20000+100*512]==0xAB);
}
