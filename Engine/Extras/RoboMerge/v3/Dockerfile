# Copyright Epic Games, Inc. All Rights Reserved.

# The p4 connection pool's helper (src/common/p4-connection-helper.cc), built against the P4 C++ API on the same
# base as the image, so it only needs libraries the image already has. Only the binary goes into the image.
FROM helix-and-node AS p4-connection-helper
ARG P4API_URL=https://cdist2.perforce.com/perforce/r25.1/bin.linux26x86_64/p4api-glibc2.12-openssl3.tgz
RUN yum install -y gcc-c++ libstdc++-static openssl-devel tar gzip
WORKDIR /build
RUN curl -sSfL "$P4API_URL" | tar xz && mv p4api-* p4api
COPY ./src/common/p4-connection-helper.cc ./
RUN g++ -std=c++17 -O2 -Wall -s -I p4api/include/p4 p4-connection-helper.cc -o p4-connection-helper -L p4api/lib \
	-Wl,--start-group -lclient -lrpc -lsupp -lp4script -lp4script_c -lp4script_curl -lp4script_sqlite -Wl,--end-group \
	-lssl -lcrypto -lpthread -ldl -lrt -static-libstdc++ -static-libgcc

FROM helix-and-node

# configure for Epic's p4 server
ENV P4PORT=perforce:1666

# set this to the robomerge account
ENV P4USER=robomerge

# BOTNAME and P4PASSWD should be set on the run (bot defaults to test just for safety)
ENV BOTNAME=test
ENV P4PASSWD=

# set the APP directory as . in the image
WORKDIR /app

# make the directory to sync branch settings to
RUN mkdir /app/data

# make the root directory for workspaces
RUN mkdir /src

# make an empty settings folder in able to run without error
RUN mkdir -p /root/.robomerge

# expose the robomerge web page
EXPOSE 8080 4433

# dump versions for easy viewing
RUN echo Node $(node -v)
RUN echo Typescript $(tsc -v)

# install dependencies
COPY ./package.json ./
COPY ./package-lock.json ./
RUN npm install

# copy and compile code
COPY ./tsconfig.json ./
COPY ./src ./src
RUN tsc
COPY --from=p4-connection-helper /build/p4-connection-helper ./bin/p4-connection-helper

# copy configuration
COPY ./version.json ./
COPY ./config ./config

# copy web resources
COPY ./public ./public
COPY ./certs ./certs

# make public folder in advance, so npm install can put things in there
COPY ./install-graphviz.js ./
RUN node ./install-graphviz.js

# copy email templates
COPY ./email_templates ./email_templates

# Copy markdown files
COPY ./*.md ./

CMD [ "node", "--require", "source-map-support/register", "dist/robo/watchdog.js" ]
