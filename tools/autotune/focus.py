"""Live focus helper: shows camera view + sharpness score (higher = sharper). Press q / Esc to quit."""
import cv2
import numpy as np

cap = cv2.VideoCapture(0, cv2.CAP_MSMF)
cap.set(cv2.CAP_PROP_FRAME_WIDTH, 1920)
cap.set(cv2.CAP_PROP_FRAME_HEIGHT, 1080)
best = 0.0
hist = []
cv2.namedWindow("focus", cv2.WINDOW_NORMAL)
cv2.resizeWindow("focus", 1280, 720)
while True:
    ok, f = cap.read()
    if not ok:
        continue
    g = cv2.cvtColor(f, cv2.COLOR_BGR2GRAY)
    h, w = g.shape
    roi = g[h // 4: 3 * h // 4, w // 4: 3 * w // 4]  # centre region
    score = cv2.Laplacian(roi, cv2.CV_64F).var()
    hist = (hist + [score])[-8:]
    s = float(np.mean(hist))
    best = max(best, s)
    hot = (g > 250).mean() * 100  # % of blown-out pixels (glare)
    view = f.copy()
    cv2.rectangle(view, (w // 4, h // 4), (3 * w // 4, 3 * h // 4), (0, 255, 0), 3)
    col = (0, 200, 0) if s > 0.85 * best else (0, 165, 255)
    cv2.putText(view, f"sharp {s:7.1f}   best {best:7.1f}", (40, 90), cv2.FONT_HERSHEY_SIMPLEX, 2.4, (0, 0, 0), 10)
    cv2.putText(view, f"sharp {s:7.1f}   best {best:7.1f}", (40, 90), cv2.FONT_HERSHEY_SIMPLEX, 2.4, col, 4)
    gcol = (0, 0, 255) if hot > 0.2 else (0, 200, 0)
    cv2.putText(view, f"glare {hot:.2f}%", (40, 180), cv2.FONT_HERSHEY_SIMPLEX, 2.0, (0, 0, 0), 10)
    cv2.putText(view, f"glare {hot:.2f}%", (40, 180), cv2.FONT_HERSHEY_SIMPLEX, 2.0, gcol, 4)
    cv2.imshow("focus", view)
    k = cv2.waitKey(1) & 0xFF
    if k in (ord("q"), 27):
        break
    if k == ord("r"):
        best = 0.0
cap.release()
cv2.destroyAllWindows()
