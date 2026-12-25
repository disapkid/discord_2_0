FROM golang:1.26-alpine AS build
WORKDIR /src/server
COPY server/go.mod server/go.sum ./
RUN go mod download
COPY server/ ./
RUN CGO_ENABLED=0 go test -count=1 ./... \
 && CGO_ENABLED=0 go build -buildvcs=false -trimpath -ldflags="-s -w" -o /krug ./cmd/krug

FROM alpine:3.21
RUN apk add --no-cache ca-certificates \
 && mkdir -p /data && chown 10001:10001 /data
COPY --from=build /krug /usr/local/bin/krug
COPY licenses/ /usr/share/doc/krug/
WORKDIR /data
USER 10001:10001
ENV KRUG_DB=/data/krug.sqlite KRUG_PORT=8787
ENTRYPOINT ["/usr/local/bin/krug"]
