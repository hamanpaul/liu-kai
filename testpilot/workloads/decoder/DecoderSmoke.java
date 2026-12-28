import com.hamanpaul.liukai.decoder.NativeIndex;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.Arrays;

public final class DecoderSmoke {
    private static void check(boolean ok) {
        if (!ok) throw new AssertionError("JNI mismatch");
    }
    private static void expect(Class<? extends Exception> type, Runnable op) {
        try { op.run(); }
        catch (Exception error) { if (type.isInstance(error)) return; throw error; }
        throw new AssertionError("Expected " + type);
    }
    private static String lookup(NativeIndex index, int mode, String key) {
        int[] text=index.candidates(mode,key);
        return new String(text,0,text.length);
    }
    public static void main(String[] args) throws Exception {
        byte[] data=Files.readAllBytes(Paths.get(args[0]));
        NativeIndex index=new NativeIndex(data);
        data[0]^=1;
        try {
            check(lookup(index,0,"x").equals("星河雲"));
            check(lookup(index,1,"x").equals("云"));
            check(lookup(index,2,".").equals("齿"));
            check(lookup(index,3,"az").equals("𠮷"));
            check(lookup(index,0,"xr").isEmpty());
            check(lookup(index,0,"").isEmpty());
            check(lookup(index,0,"xxxxx").isEmpty() && lookup(index,0,"\u0178").isEmpty());
            check(Arrays.equals(index.codesOf(3,0x20bb7),new String[]{"a","az"}));
            check(Arrays.equals(index.codesOf(0,'海'),new String[]{"z","xz"}));
            check(index.codesOf(1,'海').length==0);
            check(index.nextMask(0,"x")==((1<<5)|(1<<22)|(1<<26)|(1<<30)));
            check(index.nextMask(0,"")!=0 && index.nextMask(0,"字")==0);
            expect(IllegalArgumentException.class,()->index.candidates(4,"x"));
            expect(NullPointerException.class,()->index.candidates(0,null));
            expect(IllegalArgumentException.class,()->new NativeIndex(data));
            for (int i=0;i<10000;++i) check(index.candidates(0,"x")[1]=='河');
            long[] nanos=new long[9];
            for (int i=0;i<nanos.length;++i) {
                long start=System.nanoTime();
                int n=0;
                for (int j=0;j<100000;++j) n+=index.candidates(0,"x")[1];
                nanos[i]=System.nanoTime()-start;
                check(n=='河'*100000);
            }
            Files.write(Paths.get(args[1]), Arrays.toString(nanos).getBytes("UTF-8"));
        } finally {
            index.close();
        }
        index.close();
        expect(IllegalStateException.class,()->index.codesOf(0,'海'));
    }
}
