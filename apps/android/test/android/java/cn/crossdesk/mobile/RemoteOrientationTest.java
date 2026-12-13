package cn.crossdesk.mobile;

import android.app.Activity;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.content.res.Resources;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.TextView;
import androidx.test.core.app.ActivityScenario;
import androidx.test.platform.app.InstrumentationRegistry;
import org.junit.After;
import org.junit.Before;
import org.junit.Test;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import static org.junit.Assert.*;

public class RemoteOrientationTest {
    private SharedPreferences policyPreferences;
    private RecordingActivity activity;
    private static final class RecordingActivity extends Activity {
        private final Context context;
        int requested=ActivityInfo.SCREEN_ORIENTATION_PORTRAIT;
        final List<Integer> requests=new ArrayList<>();
        RecordingActivity(Context context){this.context=context;}
        @Override public Resources getResources(){return context.getResources();}
        @Override public WindowManager getWindowManager(){return context.getSystemService(WindowManager.class);}
        @Override public int getRequestedOrientation(){return requested;}
        @Override public void setRequestedOrientation(int orientation){requested=orientation;requests.add(orientation);}
    }
    @Before public void prepare(){
        var instrumentation=InstrumentationRegistry.getInstrumentation();
        policyPreferences=instrumentation.getTargetContext().getSharedPreferences("orientation-policy-tests",Context.MODE_PRIVATE);
        policyPreferences.edit().clear().commit();
        instrumentation.runOnMainSync(()->activity=new RecordingActivity(instrumentation.getTargetContext()));
    }
    @After public void clear(){policyPreferences.edit().clear().commit();}

    @Test public void defaultAndLegacySettingsNeverEnablePortraitOrFullSensor(){
        assertEquals(RemoteOrientation.LANDSCAPE,RemoteOrientation.preference(policyPreferences));
        for(boolean old:new boolean[]{false,true}){
            policyPreferences.edit().putBoolean("autoLandscape",old).commit();
            assertEquals(RemoteOrientation.LANDSCAPE,RemoteOrientation.preference(policyPreferences));
        }
        policyPreferences.edit().putInt(RemoteOrientation.PREFERENCE,42).commit();
        assertEquals(RemoteOrientation.LANDSCAPE,RemoteOrientation.preference(policyPreferences));
        policyPreferences.edit().putString(RemoteOrientation.PREFERENCE,"automatic").commit();
        assertEquals(RemoteOrientation.LANDSCAPE,RemoteOrientation.preference(policyPreferences));
    }
    @Test public void fullscreenReturnKeepsDefaultLandscapeAndEndedSessionCannotChangeHome(){
        RemoteOrientation policy=new RemoteOrientation(activity);policy.begin(RemoteOrientation.preference(policyPreferences),true);
        assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE,activity.requested);
        for(int i=0;i<3;i++){
            policy.update(false);assertEquals(ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED,activity.requested);
            policy.update(true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE,activity.requested);
        }
        assertFalse(activity.requests.contains(ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR));
        policy.end();int count=activity.requests.size();activity.requested=ActivityInfo.SCREEN_ORIENTATION_PORTRAIT;
        policy.update(true);policy.rotate(true);assertEquals(count,activity.requests.size());
        assertEquals(ActivityInfo.SCREEN_ORIENTATION_PORTRAIT,activity.requested);
    }
    @Test public void onlyExplicitAutomaticSelectionAllowsBothAxesAndPersists(){
        RemoteOrientation policy=new RemoteOrientation(activity);policy.begin(RemoteOrientation.LANDSCAPE,true);
        RemoteOrientation.save(policyPreferences,RemoteOrientation.AUTOMATIC);
        policy.select(RemoteOrientation.preference(policyPreferences),true);
        assertEquals(ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR,activity.requested);
        policy.update(false);policy.update(true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR,activity.requested);
        assertEquals(RemoteOrientation.AUTOMATIC,RemoteOrientation.preference(policyPreferences));
        policy.select(RemoteOrientation.PORTRAIT,true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT,activity.requested);
        policy.update(false);policy.update(true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT,activity.requested);
        policy.select(RemoteOrientation.LANDSCAPE,true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE,activity.requested);
    }
    @Test public void rotateButtonCannotCrossTheSelectedAxisAndSensorCanBeRestored(){
        RemoteOrientation policy=new RemoteOrientation(activity);policy.begin(RemoteOrientation.LANDSCAPE,true);
        policy.rotate(true);int first=activity.requested;assertTrue(first==ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE||first==ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE);
        policy.rotate(true);int second=activity.requested;assertTrue(second==ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE||second==ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE);assertNotEquals(first,second);
        policy.select(RemoteOrientation.LANDSCAPE,true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE,activity.requested);
        policy.select(RemoteOrientation.PORTRAIT,true);policy.rotate(true);first=activity.requested;
        assertTrue(first==ActivityInfo.SCREEN_ORIENTATION_PORTRAIT||first==ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT);
        policy.rotate(true);second=activity.requested;assertTrue(second==ActivityInfo.SCREEN_ORIENTATION_PORTRAIT||second==ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT);assertNotEquals(first,second);
    }
    @Test public void staleRestoreCannotBypassModeAndValidManualDirectionSurvivesWindowing(){
        RemoteOrientation policy=new RemoteOrientation(activity);policy.begin(RemoteOrientation.LANDSCAPE,true);
        for(int stale:new int[]{ActivityInfo.SCREEN_ORIENTATION_PORTRAIT,ActivityInfo.SCREEN_ORIENTATION_REVERSE_PORTRAIT,ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR,999}){
            policy.restore(stale,true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE,activity.requested);
        }
        policy.restore(ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE,true);
        int savedMode=policy.mode(),savedLock=policy.locked();policy.end();
        RemoteOrientation restored=new RemoteOrientation(activity);restored.begin(savedMode,false);restored.restore(savedLock,false);
        assertEquals(ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED,activity.requested);
        restored.rotate(false);restored.update(true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE,activity.requested);
        restored.select(RemoteOrientation.PORTRAIT,true);restored.restore(savedLock,true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT,activity.requested);
    }
    @Test public void invalidSelectionFallsBackToLandscapeAndSavingRetiresLegacyToggle(){
        policyPreferences.edit().putBoolean("autoLandscape",false).commit();
        RemoteOrientation.save(policyPreferences,RemoteOrientation.PORTRAIT);
        assertFalse(policyPreferences.contains("autoLandscape"));assertEquals(RemoteOrientation.PORTRAIT,RemoteOrientation.preference(policyPreferences));
        RemoteOrientation.save(policyPreferences,-1);assertEquals(RemoteOrientation.LANDSCAPE,RemoteOrientation.preference(policyPreferences));
        RemoteOrientation policy=new RemoteOrientation(activity);policy.begin(999,true);assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE,activity.requested);
    }
    private static TextView find(View root,String text){
        if(root instanceof TextView&&text.contentEquals(((TextView)root).getText()))return (TextView)root;
        if(root instanceof ViewGroup){ViewGroup group=(ViewGroup)root;for(int i=0;i<group.getChildCount();i++){TextView value=find(group.getChildAt(i),text);if(value!=null)return value;}}
        return null;
    }
    private static TextView option(View root,String label){TextView view=find(root,L10n.tr(label));assertNotNull(label,view);return view;}
    private static void invoke(Object target,String name,Class<?>[] types,Object... values){
        try{var method=target.getClass().getDeclaredMethod(name,types);method.setAccessible(true);method.invoke(target,values);}catch(Exception e){throw new AssertionError(e);}
    }
    @Test public void settingsExposeLandscapeDefaultAndRememberExplicitModeAcrossRecreation(){
        Context context=InstrumentationRegistry.getInstrumentation().getTargetContext();SharedPreferences preferences=context.getSharedPreferences("settings",Context.MODE_PRIVATE);Map<String,?> saved=preferences.getAll();
        String[] keys={RemoteOrientation.PREFERENCE,"autoLandscape","networkConsent","host","port"};
        preferences.edit().remove(RemoteOrientation.PREFERENCE).putBoolean("autoLandscape",false).putBoolean("networkConsent",true).putString("host","127.0.0.1").putInt("port",1).commit();
        try(ActivityScenario<MainActivity> scenario=ActivityScenario.launch(MainActivity.class)){
            scenario.onActivity(a->{
                invoke(a,"settings",new Class<?>[0]);View root=a.getWindow().getDecorView();option(root,"显示方向");
                assertTrue(option(root,"横屏").isSelected());option(root,"自动旋转").performClick();assertEquals(RemoteOrientation.AUTOMATIC,RemoteOrientation.preference(preferences));
            });
            scenario.recreate();
            scenario.onActivity(a->{invoke(a,"settings",new Class<?>[0]);View root=a.getWindow().getDecorView();assertTrue(option(root,"自动旋转").isSelected());option(root,"竖屏").performClick();assertEquals(RemoteOrientation.PORTRAIT,RemoteOrientation.preference(preferences));});
        }finally{
            SharedPreferences.Editor edit=preferences.edit();for(String key:keys){edit.remove(key);Object value=saved.get(key);if(value instanceof Boolean)edit.putBoolean(key,(Boolean)value);else if(value instanceof String)edit.putString(key,(String)value);else if(value instanceof Integer)edit.putInt(key,(Integer)value);}edit.commit();
        }
    }
    @Test public void remoteDirectionPanelAppliesModeAndRestoresSensorWithoutChangingMode(){
        InstrumentationRegistry.getInstrumentation().runOnMainSync(()->{
            RemoteOrientation policy=new RemoteOrientation(activity);policy.begin(RemoteOrientation.LANDSCAPE,true);
            SessionControls.Actions actions=new SessionControls.Actions(){
                public void disconnect(){}public void display(){}public void clipboard(){}public void key(int v){}public void chord(int k,int[] m){}
                public void shortcut(int v){}public void text(String v){}public void mute(){}public void mouse(){}public void videoSettings(int f,int v){}
                public void sendFile(){}public void saveFile(){}public void secureAttention(){}public void rotate(){}public void showDesktop(){}public void showWindows(){}public void viewOnly(boolean v){}
                public int displayOrientation(){return policy.mode();}public boolean orientationLocked(){return policy.locked()!=ActivityInfo.SCREEN_ORIENTATION_UNSPECIFIED;}
                public void displayOrientation(int mode){RemoteOrientation.save(policyPreferences,mode);policy.select(mode,true);}
            };
            Context context=InstrumentationRegistry.getInstrumentation().getTargetContext();SessionControls controls=new SessionControls(context,new MobileUi(context,true),inset->{},actions);
            invoke(controls,"openMenu",new Class<?>[]{String.class},"orientation");
            assertTrue(option(controls,"横屏").isSelected());option(controls,"竖屏").performClick();assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT,activity.requested);
            assertEquals(RemoteOrientation.PORTRAIT,RemoteOrientation.preference(policyPreferences));
            policy.rotate(true);invoke(controls,"openMenu",new Class<?>[]{String.class},"orientation");option(controls,"恢复重力感应").performClick();assertEquals(ActivityInfo.SCREEN_ORIENTATION_SENSOR_PORTRAIT,activity.requested);
            option(controls,"自动旋转").performClick();assertEquals(ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR,activity.requested);controls.closeMenu();policy.end();
        });
    }
}
