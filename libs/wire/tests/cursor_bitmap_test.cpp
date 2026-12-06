#include <cursor_bitmap.h>
#include <remote_action.h>
#include <nlohmann/json.hpp>
#include <cassert>
#include <iostream>
int main(){
  using namespace crossdesk;
  std::vector<uint32_t> pixels(32*48,0);pixels[40]=0x8033ff11;pixels[41]=0xff1234ab;
  auto image=CursorBitmap::Encode(32,48,3,5,pixels);
  assert(image.Valid());assert(image.Id());
  auto original_id=image.Id();image.source_width=1920;image.source_height=1080;
  assert(image.Valid());assert(image.Id()!=original_id);
  RemoteAction outgoing{};outgoing.type=ControlType::cursor_state;
  outgoing.cs.seq=0xffffffff;outgoing.cs.visible=true;outgoing.cs.shape=RemoteCursorShape::text;
  outgoing.cs.render_mode=CursorRenderMode::separate;outgoing.cs.bitmap_id=image.Id();outgoing.cursor_bitmap=image;
  RemoteAction incoming{};assert(incoming.from_json(outgoing.to_json()));
  assert(incoming.cursor_bitmap.argb_runs==image.argb_runs);assert(incoming.cs.bitmap_id==image.Id());
  auto j=nlohmann::json::parse(outgoing.to_json());j["cursor_state"]["bitmap"]["width"]=257;
  assert(!incoming.from_json(j.dump()));
  j=nlohmann::json::parse(outgoing.to_json());j["cursor_state"]["bitmap"]["argb_runs"]="ff00000000";
  assert(!incoming.from_json(j.dump()));
  j=nlohmann::json::parse(outgoing.to_json());j["cursor_state"]["bitmap"]["hotspot_y"]=-1;
  assert(!incoming.from_json(j.dump()));
  j=nlohmann::json::parse(outgoing.to_json());j["cursor_state"]["bitmap_id"]=17;
  assert(!incoming.from_json(j.dump()));
  outgoing.cursor_bitmap={};assert(incoming.from_json(outgoing.to_json()));assert(incoming.cursor_bitmap.argb_runs.empty());
  assert(incoming.from_json("{\"type\":8,\"cursor_state\":{\"seq\":1,\"visible\":true,\"shape\":7}}"));assert(incoming.cs.bitmap_id==0);
  assert(CursorBitmap::Encode(257,1,0,0,std::vector<uint32_t>(257)).argb_runs.empty());
  for(size_t i=0;i<pixels.size();++i)pixels[i]=uint32_t(i);
  assert(CursorBitmap::Encode(32,48,0,0,pixels).Valid());
  assert(CursorBitmap::Encode(256,256,0,0,std::vector<uint32_t>(65536)).Valid());
  std::cout<<"PASS cursor image bounds, alpha/hotspot, malformed packets, bitmap references and legacy wire\n";
}
