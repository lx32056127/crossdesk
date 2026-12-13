package cn.crossdesk.mobile;

import android.graphics.Bitmap;
import org.json.JSONObject;

/** Per-connection cursor state. Protocol time uses unsigned serial arithmetic. */
final class RemoteCursor {
    static final int LEGACY=0, SEPARATE=1, EMBEDDED=2, HIDDEN=3, UNKNOWN=4;
    enum Mode { LOCAL, HOST, SMART, GAME }
    static final long SMART_DELAY_MS=64, STALE_MS=1500;
    Mode mode=Mode.SMART;
    private boolean received, feedbackAfterMove;
    private long sequence, staleAt, positionUntil, localUntil, bitmapId, otherDisplayUntil;
    private int heldShape, selectedDisplay;
    float x=.5f,y=.5f,offsetX,offsetY;
    boolean positionChanged;
    Bitmap bitmap;
    int hotspotX,hotspotY,sourceWidth,sourceHeight;

    void selectDisplay(int display) {
        if(selectedDisplay==display)return;
        selectedDisplay=display;
        invalidate();
    }
    void invalidate() {
        // Keep the serial watermark across focus and display changes.
        staleAt=positionUntil=localUntil=otherDisplayUntil=0;
        positionChanged=feedbackAfterMove=false;
    }
    boolean receive(JSONObject message,long now) {
        JSONObject state=message.optJSONObject("cursor_state");
        if(message.optInt("type",-1)!=8 || state==null)return false;
        try {
            int display=state.optInt("display_id",-1);
            if(display < -1 || display > 31)return false;
            long next=state.getLong("seq");
            if(next<0||next>0xffffffffL)return false;
            long distance=(next-sequence)&0xffffffffL;
            if(received&&(distance==0||distance>=0x80000000L))return false;
            int shape=state.getInt("shape"),mode=state.optInt("render_mode",0);
            if(shape<0||shape>28)return false;
            if(mode<0||mode>UNKNOWN)mode=LEGACY;
            boolean visible=state.getBoolean("visible");
            boolean update=state.optBoolean("position_update",true);
            boolean applyPosition=update&&state.optBoolean("position_valid",false);
            float nextX=(float)state.optDouble("x",.5),nextY=(float)state.optDouble("y",.5);
            float dx=(float)state.optDouble("visual_offset_x",0),dy=(float)state.optDouble("visual_offset_y",0);
            if(!Float.isFinite(nextX)||!Float.isFinite(nextY)||!Float.isFinite(dx)||!Float.isFinite(dy))return false;
            long imageId=state.optLong("bitmap_id",0);
            if(imageId<0||imageId>0xffffffffL)return false;
            if(display!=-1 && display!=selectedDisplay) {
                if(!applyPosition || mode==UNKNOWN)return false;
                // Advance the watermark without adopting a different screen's appearance.
                sequence=next;received=true;positionChanged=feedbackAfterMove=false;
                positionUntil=0;otherDisplayUntil=now+STALE_MS;
                return true;
            }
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
            if(mode==UNKNOWN)return true; // A failed sample cannot extend the previous one's lifetime.
            staleAt=now+STALE_MS;
            boolean separate=visible && shape!=1 && (mode==SEPARATE || mode==LEGACY);
            heldShape=separate?shape:1;
            bitmapId=imageId;bitmap=nextImage;hotspotX=hx;hotspotY=hy;sourceWidth=sw;sourceHeight=sh;
            offsetX=Math.max(-1,Math.min(1,dx));offsetY=Math.max(-1,Math.min(1,dy));
            if(update){
                otherDisplayUntil=0;
                positionUntil=applyPosition?now+STALE_MS:0;
                positionChanged=feedbackAfterMove=applyPosition;
                if(applyPosition){
                    x=Math.max(0,Math.min(1,nextX));y=Math.max(0,Math.min(1,nextY));
                }
            }
            return true;
        }catch(org.json.JSONException|IllegalArgumentException error){return false;}
    }
    boolean hasState(){return received;}
    boolean otherDisplay(long now){return now<otherDisplayUntil;}
    boolean fresh(long now){return now<staleAt && !otherDisplay(now);}
    int shape(long now){return fresh(now)?heldShape:0;}
    void noteInput(long now,boolean moved){
        localUntil=now+SMART_DELAY_MS;
        // A pre-move sample must not pull the pointer back on shape-only hosts.
        if(moved){feedbackAfterMove=false;otherDisplayUntil=0;}
    }
    boolean hasPosition(long now){return fresh(now) && now<positionUntil && heldShape!=1;}
    boolean useHostPosition(long now,boolean busy){
        if(!hasPosition(now))return false;
        return switch(mode){
            case LOCAL -> false;
            case HOST,GAME -> true;
            case SMART -> feedbackAfterMove && !busy && now>=localUntil;
        };
    }
    long nextUpdate(long now){
        if(otherDisplay(now))return otherDisplayUntil-now;
        long next=staleAt;
        if(positionUntil>now)next=Math.min(next,positionUntil);
        if(mode==Mode.SMART && feedbackAfterMove && localUntil>now)next=Math.min(next,localUntil);
        return next-now;
    }
}
