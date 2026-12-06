package cn.crossdesk.mobile;

import android.graphics.Bitmap;
import org.json.JSONObject;

/** Per-connection cursor state. Protocol time uses unsigned serial arithmetic. */
final class RemoteCursor {
    static final int LEGACY=0, SEPARATE=1, EMBEDDED=2, HIDDEN=3, UNKNOWN=4;
    private boolean received, unavailable, recover, macLocator=true;
    private long sequence, staleAt, inputAt=-1, bitmapId;
    private int heldShape, lastShape, reason;
    int display=-1;
    float x=.5f,y=.5f,offsetX,offsetY;
    boolean positionChanged;
    Bitmap bitmap;
    int hotspotX,hotspotY,sourceWidth,sourceHeight;
    String platform="";

    boolean receive(JSONObject message,long now) {
        JSONObject state=message.optJSONObject("cursor_state");
        if(message.optInt("type",-1)!=8 || state==null)return false;
        try {
            long next=state.getLong("seq");
            if(next<0||next>0xffffffffL)return false;
            long distance=(next-sequence)&0xffffffffL;
            if(received&&(distance==0||distance>=0x80000000L))return false;
            int shape=state.getInt("shape"),mode=state.optInt("render_mode",0);
            if(shape<0||shape>28)return false;
            if(mode<0||mode>UNKNOWN)mode=LEGACY;
            boolean visible=state.getBoolean("visible");
            boolean applyPosition=state.optBoolean("position_update",true)&&state.optBoolean("position_valid",false);
            float nextX=(float)state.optDouble("x",.5),nextY=(float)state.optDouble("y",.5);
            float dx=(float)state.optDouble("visual_offset_x",0),dy=(float)state.optDouble("visual_offset_y",0);
            if(!Float.isFinite(nextX)||!Float.isFinite(nextY)||!Float.isFinite(dx)||!Float.isFinite(dy))return false;
            long imageId=state.optLong("bitmap_id",0);
            if(imageId<0||imageId>0xffffffffL)return false;
            Bitmap nextImage=bitmap;
            int hx=hotspotX,hy=hotspotY,sw=sourceWidth,sh=sourceHeight;
            if(imageId!=bitmapId)nextImage=null;
            JSONObject image=state.optJSONObject("bitmap");
            if(image!=null && (imageId!=bitmapId || nextImage==null)) {
                int width=image.getInt("width"),height=image.getInt("height");
                hx=image.getInt("hotspot_x");hy=image.getInt("hotspot_y");
                sw=image.optInt("source_width",0);sh=image.optInt("source_height",0);
                if(sw<0||sh<0||sw>32768||sh>32768||(sw==0)!=(sh==0))return false;
                if(width<1||height<1||width>256||height>256||hx<0||hy<0||hx>=width||hy>=height)return false;
                String runs=image.getString("argb_runs");
                if(runs.isEmpty()||runs.length()>48000||runs.length()%10!=0)return false;
                int[] pixels=new int[width*height];int offset=0;
                for(int i=0;i<runs.length();i+=10){
                    int count=Integer.parseInt(runs.substring(i,i+2),16);
                    int color=(int)Long.parseLong(runs.substring(i+2,i+10),16);
                    if(count==0||offset+count>pixels.length)return false;
                    java.util.Arrays.fill(pixels,offset,offset+count,color);offset+=count;
                }
                if(offset!=pixels.length)return false;
                nextImage=Bitmap.createBitmap(pixels,width,height,Bitmap.Config.ARGB_8888);
            }
            sequence=next;received=true;positionChanged=false;
            if(mode==UNKNOWN){
                if(!unavailable)staleAt=now+1500;
                unavailable=true;return true;
            }
            unavailable=false;staleAt=now+1500;
            reason=mode==HIDDEN?state.optInt("hidden_reason",0):0;
            boolean separate=mode==SEPARATE||(mode==LEGACY&&visible);
            if(separate)macLocator=shape!=1;else if(reason!=1)macLocator=false;
            heldShape=separate?shape:1;
            if(heldShape!=1)lastShape=heldShape;
            if(reason!=3)recover=false;
            bitmapId=imageId;bitmap=separate?nextImage:null;hotspotX=hx;hotspotY=hy;sourceWidth=sw;sourceHeight=sh;
            offsetX=Math.max(-1,Math.min(1,dx));offsetY=Math.max(-1,Math.min(1,dy));
            if(applyPosition){
                display=state.optInt("display_id",-1);
                x=Math.max(0,Math.min(1,nextX));y=Math.max(0,Math.min(1,nextY));positionChanged=true;
            }
            return true;
        }catch(org.json.JSONException|IllegalArgumentException error){return false;}
    }
    boolean hasState(){return received;}
    void noteInput(long now){inputAt=now;}
    int shape(long now){
        if(!received)return 0;
        if("macos".equals(platform)&&!unavailable&&reason==1&&macLocator)return lastShape;
        boolean recent=inputAt>=0&&now-inputAt<1500;
        if("windows".equals(platform)&&!unavailable&&reason==2&&recent)return 0;
        if((now>=staleAt||(!unavailable&&reason==3))&&recent)recover=true;
        return recover?lastShape:heldShape;
    }
    boolean recentlyControlled(long now){return inputAt>=0&&now-inputAt<300;}
}
