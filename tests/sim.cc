// Run the firmware scoring code unchanged. Hardware, network and storage are stubs.
#include "Timing.cpp"
#include <random>
Settings settings;
int uploads;
void lights_fault_flash(uint8_t){}
void lights_show_ended(){}
void lights_set_winner(int8_t){}
void ws_broadcast_live(){}
void apiupload_queue_final(){uploads++;}
void edge(int64_t at,int lane,int beam,bool active=true){
  assert(at>=clockUs);
  clockUs=at;
  timing_capture(lane,beam,active);
}
void tick(int64_t at){
  assert(at>=clockUs);
  clockUs=at;
  timing_tick_inputs();
}
int64_t beginRun(){
  timing_reset_current();
  clockUs+=1000000;
  timing_start();
  return clockUs+4006000;
}
int main(){
  settings.maxDogs=4;
  settings.debounceStart=settings.debounceEarly=150;
  timing_begin();
  std::mt19937 rng(730);
  for(int i=0;i<100000;i++){
    auto green=beginRun();
    int offset=i%3-1;
    auto first=green+offset;
    if(offset<0) edge(first,0,0);
    clockUs=green;
    timing_green();
    if(offset>=0) edge(first,0,0);
    edge(first+10000,0,0,false);
    tick(first+15000);
    auto& l=race.lanes[0];
    assert(l.nextDogToStart==1 && l.dogFaults[0]==(offset<0));
    assert(fabs(l.startTimeSec-offset/1e6f)<1e-8);
    edge(first+2499999,0,1);
    edge(first+2511000,0,1,false);
    edge(first+2600000,0,0);
    edge(first+2609999,0,0,false);
    for(int dog=1;dog<=4;dog++){
      int gap=i%5==0?0:int(rng()%20001)-10000;
      auto s=first+dog*4000000LL, p=s+gap;
      if(gap>=0) edge(s,0,0);
      edge(p,0,1);
      if(gap<0) edge(s,0,0);
      if(rng()%2) tick(s+10000);
      edge(s+12000,0,0,false);
      edge(s+23000,0,1,false);
      tick(s+33000);
      assert(l.finishedCount==dog && l.dogTimes[dog-1]==4.0f);
      if(dog<4) assert(l.dogFaults[dog]==(gap>0));
    }
    timing_end();
    timing_end();
    assert(uploads==i+1 && race.winner==0);
  }
  auto g=beginRun();
  edge(g-30000,0,0);
  tick(g-15000);
  clockUs=g; timing_green();
  assert(race.lanes[0].startTimeSec==-0.03f);
  edge(g,1,0);
  tick(g+10000);
  edge(g+20000,0,0,false);
  edge(g+20000,1,0,false);
  edge(g+2470000,0,1); // exactly 2.5 seconds after left start
  edge(g+3000000,0,0);
  edge(g+3000000,1,0);
  clockUs+=10000;
  timing_end(); // process queued finish without another tick
  assert(!race.lanes[0].dogFaults[1] && race.lanes[1].dogFaults[1]);
  assert(race.winner==-1);
  WebServer web;
  timing_csv(web);
  assert(web.csv.find("S early pass")!=String::npos);
  settings.singleLaneTest=true;
  g=beginRun();
  clockUs=g; timing_green();
  edge(g,1,0);
  tick(g+15000);
  assert(!race.lanes[1].nextDogToStart);
  for(int i=0;i<200;i++) edge(g+20000+i,0,0,i%2);
  tick(g+1000000);
  timing_end();
  assert(timing_drops()==73 && uploads==100001 && race.winner==-1);
  beginRun();
  assert(!timing_drops() && !race.lanes[0].nextDogToStart);
  puts("PASS 100000 four-dog simulations + green, lockout, dual-lane, CSV, overflow and reset checks");
}
