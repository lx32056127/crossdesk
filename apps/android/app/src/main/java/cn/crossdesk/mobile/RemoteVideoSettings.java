package cn.crossdesk.mobile;

import org.json.JSONObject;

/** Same request/acknowledgement and rollback rules as the iOS controller. */
final class RemoteVideoSettings {
    static final String DEFAULT_QUALITY = "defaultVideoQuality";
    static final String DEFAULT_FRAME_RATE = "defaultVideoFrameRate";
    static int recommendedQuality(int longEdge) { return longEdge > 0 && longEdge <= 1280 ? 0 : 1; }
    static String[] preferences(){return new String[]{L10n.tr("游戏低延迟"),L10n.tr("办公高画质"),L10n.tr("平衡")};}
    static String[] details(){return new String[]{
        L10n.tr("优先保持画面流畅，带宽或编码压力较大时会更积极地降低分辨率。"),
        L10n.tr("始终保持较高分辨率，带宽不足时通过降低帧率来保证画面清晰度。"),
        L10n.tr("兼顾清晰度和流畅度，只在持续压力下逐步降低分辨率。")};}
    static boolean validFrameRate(long rate) {
        return rate == 30 || rate == 60 || rate == 120 || rate == 144;
    }
    static final class Values {
        final int quality,frameRate,preference,bitrateMbps;
        Values(int quality,int frameRate,int preference){this(quality,frameRate,preference,0);}
        Values(int quality,int frameRate,int preference,int bitrateMbps){this.quality=quality;this.frameRate=frameRate;this.preference=preference;this.bitrateMbps=bitrateMbps;}
        boolean valid(){return quality>=0&&quality<=2&&validFrameRate(frameRate)&&preference>=0&&preference<=2&&bitrateMbps>=0&&bitrateMbps<=100;}
        JSONObject status(long requestId,boolean accepted){
            try{return new JSONObject().put("type",12).put("video_settings",new JSONObject().put("quality",quality).put("frame_rate",frameRate).put("preference",preference).put("request_id",requestId).put("accepted",accepted));}
            catch(org.json.JSONException impossible){throw new IllegalStateException(impossible);}
        }
    }
    boolean supported,highFrameRate,bitrateSupported,pending,failed;
    private final java.util.LinkedHashMap<Long,Values> requests=new java.util.LinkedHashMap<>();
    private final java.util.HashSet<Long> subscriptions=new java.util.HashSet<>();
    Values selection,applied;
    long requestId,appliedRequestId;
    RemoteVideoSettings(int preference){this(preference,1920);}
    RemoteVideoSettings(int preference,int displayLongEdge){
        // Start within common mobile decoder limits. Hardware availability and
        // maximum resolution vary, and AV1 may still need software fallback.
        // Small screens need no more than 720p; larger screens start at 1080p.
        // All quality/frame-rate choices remain available for manual adjustment.
        selection=applied=new Values(displayLongEdge>0&&displayLongEdge<=1280?0:1,30,preference>=0&&preference<=2?preference:1);
    }
    void setSupported(boolean value){setSupported(value,false);}
    void setSupported(boolean value,boolean high){setSupported(value,high,false);}
    void setSupported(boolean value,boolean high,boolean bitrate){supported=value;highFrameRate=value&&high;bitrateSupported=value&&bitrate;if(!value){selection=applied;pending=false;failed=false;requests.clear();subscriptions.clear();}}
    long begin(Values value){
        if(!supported||!value.valid()||(!highFrameRate&&value.frameRate>60))return -1;
        requestId=(requestId+1)&0xffffffffL;if(requestId==0)requestId=1;
        requests.put(requestId,value);if(bitrateSupported)subscriptions.add(requestId);
        while(requests.size()>64){long oldest=requests.keySet().iterator().next();requests.remove(oldest);subscriptions.remove(oldest);}
        selection=value;pending=true;failed=false;return requestId;
    }
    void receive(Values value,long responseId,boolean accepted){
        if(!supported||!value.valid()||(!highFrameRate&&value.frameRate>60)||responseId<0||responseId>0xffffffffL||(int)(requestId-responseId)<0)return;
        if(accepted&&(int)(responseId-appliedRequestId)>=0){applied=value;appliedRequestId=responseId;}
        if(responseId!=requestId)return;
        pending=false;failed=!accepted;selection=applied;
    }
    void receive(JSONObject message){
        try{
            if("deskhub_preview_status".equals(message.optString("type"))){
                if(!bitrateSupported||!isInteger(message.opt("version"))||message.getLong("version")!=1||
                    !isInteger(message.opt("request_id"))||!(message.opt("accepted") instanceof Boolean))return;
                long id=message.getLong("request_id");Values value=requests.get(id);
                if(value!=null&&subscriptions.contains(id))receive(value,id,message.getBoolean("accepted"));
                return;
            }
            if(message.getInt("type")!=12)return;
            JSONObject settings=message.getJSONObject("video_settings");
            for(String key:new String[]{"quality","frame_rate","preference","request_id"}){
                Object value=settings.get(key);if(!(value instanceof Integer)&&!(value instanceof Long))return;
            }
            long quality=settings.getLong("quality"),rate=settings.getLong("frame_rate"),preference=settings.getLong("preference");
            if(quality<0||quality>2||!validFrameRate(rate)||preference<0||preference>2)return;
            Object accepted=settings.opt("accepted");if(accepted!=null&&!(accepted instanceof Boolean))return;
            long id=settings.getLong("request_id");
            if(subscriptions.contains(id))return;
            Values sent=requests.get(id);
            receive(new Values((int)quality,(int)rate,(int)preference,sent==null?0:sent.bitrateMbps),id,Boolean.TRUE.equals(accepted));
        }catch(org.json.JSONException ignored){ }
    }
    private static boolean isInteger(Object value){return value instanceof Integer||value instanceof Long;}
    void expire(long expiredId){if(pending&&expiredId==requestId){selection=applied;pending=false;failed=true;}}
    String feedback(){return !supported?L10n.tr("连接建立后可调整，需被控端支持。"):failed?L10n.tr("调整失败，请重试。"):"";}
}
