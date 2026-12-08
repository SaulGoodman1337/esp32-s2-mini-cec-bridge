#include "sim.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "../src/cec_bus.h"
#include "../src/cec_hal.h"
#include <map>
#include <string>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>

static int64_t g_now = 0;
static std::multimap<int64_t, std::function<void()>> g_ev;
static uint64_t g_seq=0;
int LAT = 30; // esp_timer dispatch latency
static bool our_low=false, tv_low=false; static bool level=true;
static void (*isr)(void*) = nullptr;
static std::function<void()> on_our_first_low;

int64_t sim_now(){return g_now;}
bool TRACE=false; static void update_line(){ bool l = !(our_low||tv_low); if (l!=level){ level=l; if(TRACE) printf("  t=%lld line=%d our=%d tv=%d\n",(long long)g_now,l,our_low,tv_low); extern void tv_edge(bool); tv_edge(l); if(isr) isr(nullptr);} }
void sim_reg_write(uint32_t r, uint32_t){ if(r==2){ if(!our_low && on_our_first_low){auto f=on_our_first_low; on_our_first_low=nullptr; f();} our_low=true;} else if(r==1) our_low=false; update_line(); }
uint32_t sim_reg_read(uint32_t){ return level ? 0xffffffff : 0; }
void at(int64_t t, std::function<void()> f){ g_ev.emplace(t,f); }
void sim_run_until(int64_t t){ while(!g_ev.empty() && g_ev.begin()->first <= t){ auto it=g_ev.begin(); g_now=it->first; auto f=it->second; g_ev.erase(it); f(); } if (g_now<t) g_now=t; }

struct sim_timer { void(*cb)(void*); bool running=false; uint64_t gen=0; };
int64_t esp_timer_get_time(){return g_now;}
esp_err_t esp_timer_create(const esp_timer_create_args_t*a, esp_timer_handle_t*h){ *h=new sim_timer{a->callback}; return 0;}
esp_err_t esp_timer_start_once(esp_timer_handle_t h, uint64_t us){ if(h->running) return ESP_ERR_INVALID_STATE; h->running=true; uint64_t g=++h->gen; at(g_now+us+LAT+(rand()%20),[h,g]{ if(h->running&&h->gen==g){h->running=false; h->cb(nullptr);} }); return 0;}
esp_err_t esp_timer_stop(esp_timer_handle_t h){ if(!h->running) return ESP_ERR_INVALID_STATE; h->running=false; return 0;}
esp_err_t gpio_config(const gpio_config_t*){return 0;}
esp_err_t gpio_install_isr_service(int){return 0;}
esp_err_t gpio_isr_handler_add(gpio_num_t, void(*f)(void*), void*){isr=f; return 0;}
struct sim_sem{bool v=false;};
SemaphoreHandle_t xSemaphoreCreateBinary(){return new sim_sem;}
BaseType_t xSemaphoreGive(SemaphoreHandle_t s){s->v=true; return 1;}
BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t s, BaseType_t*w){s->v=true; if(w)*w=1; return 1;}
// Hardware-Timer-Ersatz: Callback nach delay + Interrupt-Latenz (LAT)
namespace cec_hal {
static oneshot_cb_t cbs[2]; static uint64_t gen[2];
int oneshot_init(int id, oneshot_cb_t cb){ cbs[id]=cb; return 0; }
int intr_flags(bool){ return 0; }
void oneshot_start(int id, int64_t d){ if(d<2)d=2; uint64_t g=++gen[id]; at(g_now+d+LAT+(rand()%10),[id,g]{ if(gen[id]==g) cbs[id](); }); }
void oneshot_stop(int id){ ++gen[id]; }
}
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, int ms){ int64_t end=g_now+(int64_t)ms*1000; while(!s->v){ if(g_ev.empty()||g_ev.begin()->first>end){ g_now = g_now>end?g_now:end; break;} sim_run_until(g_ev.begin()->first);} if(s->v){s->v=false; return 1;} return 0;}
void vTaskDelay(int t){ sim_run_until(g_now+t*1000); }
void taskYIELD(){ sim_run_until(g_now+10); }

// ---------------- TV model ----------------
std::vector<int> tv_ack_las = {0};
struct { bool active=false; int64_t t_fall=0; int bitpos=0, len=0; uint8_t b=0, buf[16]; bool ack=false, eom=false; std::vector<int> acks; } tv;
std::vector<std::vector<uint8_t>> tv_frames; std::vector<std::vector<int>> tv_frame_acks;
void tv_edge(bool l){
  if(!l){ tv.t_fall=g_now; if(tv.active&&tv.bitpos==9&&tv.ack){ tv_low=true; at(tv.t_fall+1500,[]{tv_low=false; update_line();}); } return; }
  int64_t low=g_now-tv.t_fall;
  if(low>3400&&low<4100){tv.active=true;tv.bitpos=0;tv.len=0;tv.b=0;tv.ack=false;tv.acks.clear();return;}
  if(!tv.active) return;
  int bit = low<1050;
  if(tv.bitpos<8){ tv.b=(tv.b<<1)|bit; if(++tv.bitpos==8){ tv.buf[tv.len++]=tv.b; if(tv.len==1){int d=tv.b&15; tv.ack=false; for(int a:tv_ack_las) if(a==d) tv.ack=true;} } }
  else if(tv.bitpos==8){tv.eom=bit; tv.bitpos=9;}
  else { tv.acks.push_back(bit); tv.bitpos=0; tv.b=0; if(tv.eom){ tv_frames.emplace_back(tv.buf,tv.buf+tv.len); tv_frame_acks.push_back(tv.acks); tv.active=false;} }
}
void tv_send(int64_t t, std::vector<uint8_t> d){
  auto low=[](int64_t a,int64_t b){ at(a,[]{tv_low=true;update_line();}); at(b,[]{tv_low=false;update_line();}); };
  low(t,t+3700); int64_t tb=t+4500;
  for(size_t i=0;i<d.size();i++) for(int p=0;p<10;p++){ int bit = p<8 ? (d[i]>>(7-p))&1 : p==8 ? (i==d.size()-1) : 1; low(tb, tb+(bit?600:1500)); tb+=2400; }
}
// ---------------- tests ----------------
int fails=0;
#define CHECK(c) do{ if(!(c)){ printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#c); fails++;} else printf("ok   %s\n", #c);}while(0)
static std::string hex(const uint8_t*d,int n){ std::string s; char b[4]; for(int i=0;i<n;i++){snprintf(b,4,i?":%02X":"%02X",d[i]); s+=b;} return s; }
int main(int argc,char**argv){
  if(argc>1) LAT=atoi(argv[1]);
  srand(1);
  CHECK(cec::begin(5,true));
  sim_run_until(100000);
  uint8_t poll=0x44;
  CHECK(cec::transmit(&poll,1,1)==cec::TxResult::Nack);
  tv_ack_las={0,4};
  CHECK(cec::transmit(&poll,1,1)==cec::TxResult::Ok);
  tv_ack_las={0};
  cec::set_logical_address(4);
  sim_run_until(g_now+5000); cec::Frame f; while(cec::receive(f)) {}
  tv_frames.clear(); tv_frame_acks.clear();
  uint8_t ivo[]={0x40,0x04}; CHECK(cec::transmit(ivo,2,2)==cec::TxResult::Ok); sim_run_until(g_now+3000);
  for(auto&v:tv_frames) printf("     tv got %s\n", hex(v.data(),v.size()).c_str());
  CHECK(tv_frames.size()==1 && tv_frames[0]==std::vector<uint8_t>({0x40,0x04}));
  CHECK(cec::receive(f) && f.echo && f.len==2);
  uint8_t as[]={0x4F,0x82,0x10,0x00}; CHECK(cec::transmit(as,4,2)==cec::TxResult::Ok); sim_run_until(g_now+3000);
  CHECK(tv_frames.size()==2 && tv_frames[1].size()==4);
  uint8_t to5[]={0x45,0x8F}; CHECK(cec::transmit(to5,2,2)==cec::TxResult::Nack);
  while(cec::receive(f)) {}
  // TV -> us: Give Physical Address
  tv_frames.clear(); tv_frame_acks.clear();
  tv_send(g_now+20000, {0x04,0x83}); sim_run_until(g_now+100000);
  CHECK(cec::receive(f) && !f.echo && !f.nack && hex(f.data,f.len)=="04:83");
  CHECK(tv_frame_acks.size()==1 && tv_frame_acks[0][0]==0 && tv_frame_acks[0][1]==0);
  // TV -> broadcast standby
  tv_send(g_now+20000, {0x0F,0x36}); sim_run_until(g_now+100000);
  CHECK(cec::receive(f) && !f.nack && hex(f.data,f.len)=="0F:36");
  // TV -> other device 5: we must not ACK
  tv_frame_acks.clear();
  tv_send(g_now+20000, {0x05,0x8F}); sim_run_until(g_now+100000);
  CHECK(cec::receive(f) && f.nack && tv_frame_acks.size()==1 && tv_frame_acks[0][0]==1);
  // long frame 16 bytes from TV
  std::vector<uint8_t> lf={0x04,0x47}; for(int i=0;i<14;i++) lf.push_back('A'+i);
  tv_send(g_now+20000, lf); sim_run_until(g_now+500000);
  CHECK(cec::receive(f) && f.len==16 && !f.nack);
  // arbitration: TV (0) starts 20us after us -> TV wins, we retry and succeed
  tv_frames.clear();
  on_our_first_low=[]{ tv_send(g_now+20, {0x0F,0x36}); };
  sim_run_until(g_now+50000);
  CHECK(cec::transmit(ivo,2,2)==cec::TxResult::Ok); sim_run_until(g_now+3000);
  sim_run_until(g_now+100000);
  bool got_tv=false, got_echo=false; while(cec::receive(f)){ printf("     rx %s echo=%d nack=%d\n",hex(f.data,f.len).c_str(),f.echo,f.nack); if(!f.echo&&hex(f.data,f.len)=="0F:36") got_tv=true; if(f.echo&&hex(f.data,f.len)=="40:04") got_echo=true; }
  CHECK(got_tv); CHECK(got_echo);
  auto s=cec::stats(); printf("stats rx=%u rxerr=%u tx=%u nack=%u arb=%u txerr=%u acks=%u\n",s.rx_frames,s.rx_errors,s.tx_frames,s.tx_nack,s.tx_arb_lost,s.tx_errors,s.acks_sent);
  CHECK(s.tx_arb_lost==1);
  printf(fails? "FAILED %d\n":"ALL PASSED\n", fails); return fails!=0;
}
