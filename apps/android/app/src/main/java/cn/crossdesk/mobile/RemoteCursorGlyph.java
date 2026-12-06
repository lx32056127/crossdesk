package cn.crossdesk.mobile;

import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;

/** Standard semantic fallback for older hosts that don't send cursor pixels. */
final class RemoteCursorGlyph {
    private RemoteCursorGlyph() { }
    static void draw(Canvas c,Paint paint,int shape) {
        if(shape==1)return;
        Path p=new Path();
        switch(shape) {
            case 7 -> { // Text insertion, anchored at the center of the stem.
                line(p,0,-9,0,9);line(p,-3,-9,3,-9);line(p,-3,9,3,9);
            }
            case 6 -> {line(p,-9,0,9,0);line(p,0,-9,0,9);}
            case 5 -> {p.addCircle(0,0,7,Path.Direction.CW);line(p,0,0,0,-4);line(p,0,0,3,2);}
            case 11,12 -> {p.addCircle(0,0,8,Path.Direction.CW);line(p,-5,-5,5,5);}
            case 3,13,14 -> {
                p.moveTo(-2,13);p.lineTo(-6,7);p.quadTo(-7,3,-4,4);p.lineTo(-2,7);
                p.lineTo(-2,-1);p.quadTo(0,-4,2,-1);p.lineTo(2,4);
                p.lineTo(5,3);p.lineTo(9,5);p.lineTo(10,12);p.lineTo(7,17);p.lineTo(0,17);p.close();
            }
            case 10,15,16,17,18,19,20,21,22,23,24,25,26,27,28 -> {
                float angle=switch(shape){case 16,17,19,26 -> 90;case 21,24,27 -> -45;case 22,23,28 -> 45;default -> 0;};
                c.rotate(angle);
                line(p,-9,0,9,0);line(p,-5,-4,-9,0);line(p,-9,0,-5,4);line(p,5,-4,9,0);line(p,9,0,5,4);
                if(shape==10){line(p,0,-9,0,9);line(p,-4,-5,0,-9);line(p,0,-9,4,-5);line(p,-4,5,0,9);line(p,0,9,4,5);}
            }
            default -> {
                p.moveTo(0,0);p.lineTo(0,17);p.lineTo(4,13);p.lineTo(8,20);p.lineTo(11,18);p.lineTo(7,11);p.lineTo(13,11);p.close();
            }
        }
        boolean filled=shape==0||shape==2||shape==3||shape==4||shape==8||shape==9||shape==13||shape==14;
        paint.setStrokeJoin(Paint.Join.ROUND);paint.setStrokeCap(Paint.Cap.ROUND);
        paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(filled?2.5f:3.5f);paint.setColor(Color.WHITE);c.drawPath(p,paint);
        paint.setStyle(filled?Paint.Style.FILL:Paint.Style.STROKE);paint.setStrokeWidth(1.5f);paint.setColor(Color.BLACK);c.drawPath(p,paint);
        if(shape==4){paint.setColor(MobileUi.BLUE);paint.setStyle(Paint.Style.STROKE);paint.setStrokeWidth(2);c.drawCircle(13,16,4,paint);}
        if(shape==8||shape==9){paint.setColor(Color.WHITE);paint.setStyle(Paint.Style.FILL);c.drawRect(7,10,18,21,paint);paint.setColor(Color.BLACK);paint.setStrokeWidth(1.5f);c.drawLine(9,15,16,15,paint);c.drawLine(12,12,12,19,paint);}
    }
    private static void line(Path path,float x,float y,float x2,float y2){path.moveTo(x,y);path.lineTo(x2,y2);}
}
