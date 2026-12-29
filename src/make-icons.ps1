# Draws the two icons: a monitor with a 2 (open) and a monitor with a back arrow (return).
Add-Type -AssemblyName System.Drawing
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
function Rounded($x,$y,$w,$h,$r){ $p=New-Object Drawing.Drawing2D.GraphicsPath; $d=2*$r; $p.AddArc($x,$y,$d,$d,180,90); $p.AddArc($x+$w-$d,$y,$d,$d,270,90); $p.AddArc($x+$w-$d,$y+$h-$d,$d,$d,0,90); $p.AddArc($x,$y+$h-$d,$d,$d,90,90); $p.CloseFigure(); $p }
function Draw-Icon($size,$kind){
  $b=New-Object Drawing.Bitmap $size,$size,([Drawing.Imaging.PixelFormat]::Format32bppArgb); $g=[Drawing.Graphics]::FromImage($b)
  $g.SmoothingMode='AntiAlias'; $g.PixelOffsetMode='HighQuality'; $s=$size/256.0; $g.ScaleTransform($s,$s)
  $stand=New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(255,176,186,200))
  $g.FillPolygon($stand,[Drawing.PointF[]]@((New-Object Drawing.PointF 104,192),(New-Object Drawing.PointF 152,192),(New-Object Drawing.PointF 160,226),(New-Object Drawing.PointF 96,226)))
  $g.FillPath($stand,(Rounded 72 220 112 16 8))
  $g.FillPath((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(255,32,40,56))),(Rounded 8 20 240 176 20))
  $rc=New-Object Drawing.RectangleF 20,32,216,152
  if($kind -eq 'back'){$c1=[Drawing.Color]::FromArgb(255,92,108,134);$c2=[Drawing.Color]::FromArgb(255,52,64,86)}else{$c1=[Drawing.Color]::FromArgb(255,56,170,255);$c2=[Drawing.Color]::FromArgb(255,18,84,206)}
  $g.FillPath((New-Object Drawing.Drawing2D.LinearGradientBrush $rc,$c1,$c2,([single]60)),(Rounded 20 32 216 152 11))
  if($kind -eq 'back'){
    $pen=New-Object Drawing.Pen ([Drawing.Color]::White),22; $pen.StartCap='Round'; $pen.EndCap='Round'; $pen.LineJoin='Round'
    $g.DrawLine($pen,80,108,178,108); $g.DrawLines($pen,[Drawing.PointF[]]@((New-Object Drawing.PointF 118,70),(New-Object Drawing.PointF 80,108),(New-Object Drawing.PointF 118,146)))
  } else {
    $f=New-Object Drawing.Drawing2D.GraphicsPath; $f.AddString('2',(New-Object Drawing.FontFamily 'Segoe UI'),1,150,(New-Object Drawing.PointF 0,0),[Drawing.StringFormat]::GenericTypographic)
    $bb=$f.GetBounds(); $m=New-Object Drawing.Drawing2D.Matrix; $m.Translate(128-$bb.X-$bb.Width/2,108-$bb.Y-$bb.Height/2); $f.Transform($m); $g.FillPath([Drawing.Brushes]::White,$f)
  }
  $g.Dispose(); $ms=New-Object IO.MemoryStream; $b.Save($ms,[Drawing.Imaging.ImageFormat]::Png); $b.Dispose(); ,$ms.ToArray() }
foreach($k in 'desktop2','back'){
  $sizes=16,20,24,32,40,48,64,80,96,128,256; $imgs=@(); foreach($z in $sizes){ $imgs+=,(Draw-Icon $z $k) }
  $o=New-Object IO.MemoryStream; $w=New-Object IO.BinaryWriter $o; $w.Write([uint16]0);$w.Write([uint16]1);$w.Write([uint16]$sizes.Count); $off=6+16*$sizes.Count
  for($i=0;$i -lt $sizes.Count;$i++){ $z=$sizes[$i]%256; $w.Write([byte]$z);$w.Write([byte]$z);$w.Write([byte]0);$w.Write([byte]0);$w.Write([uint16]1);$w.Write([uint16]32);$w.Write([uint32]$imgs[$i].Length);$w.Write([uint32]$off); $off+=$imgs[$i].Length }
  foreach($i in $imgs){$w.Write([byte[]]$i)}; [IO.File]::WriteAllBytes("$here\$k.ico",$o.ToArray()) }
